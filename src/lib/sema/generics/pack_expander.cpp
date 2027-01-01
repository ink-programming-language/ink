#include "ink/sema/generics/pack_expander.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <string>

namespace ink::sema
{
    namespace
    {
        namespace ast = frontend::ast;

        bool isPackLenCall(const ast::CallExpr* Call) noexcept
        {
            INK_RETURN_IF(Call == nullptr || Call->Callee == nullptr, false);
            const auto* Id = ast::dynCast<ast::IdentifierExpr>(Call->Callee);
            INK_RETURN_IF(Id == nullptr, false);
            return core::NamePool::instance().text(Id->Name) == "packLen";
        }
    } // namespace

    PackExpander::PackExpander(SemaSession& Session)
        : Session(Session)
    {
    }

    PackLengthMap PackExpander::buildPackLengthMap(const SemaSession& Session, ScopeId Scope, const std::unordered_map<core::Name, ValuePackBinding>* ValuePacks)
    {
        PackLengthMap Map;
        for (ScopeId Cursor = Scope; Cursor.valid(); Cursor = Session.nameResolver().scope(Cursor).Parent)
        {
            const LexicalScopeNode& Node = Session.nameResolver().scope(Cursor);
            for (const auto& [Name, Arg] : Node.BoundTemplateArgs)
            {
                if (Arg.isPack() && !Map.contains(Name))
                {
                    Map.emplace(Name, Arg.packElements().size());
                }
            }
        }
        if (ValuePacks != nullptr)
        {
            for (const auto& [Name, Binding] : *ValuePacks)
            {
                Map.insert_or_assign(Name, Binding.Elements.size());
            }
        }
        return Map;
    }

    void PackExpander::scanExprForPacks(const ast::Expr* Expr, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutNames) const
    {
        INK_RETURN_IF(Expr == nullptr, );
        switch (Expr->getKind())
        {
        case ast::ExprKind::Identifier:
            {
                const auto* Id = ast::cast<ast::IdentifierExpr>(Expr);
                if (KnownPacks.contains(Id->Name))
                {
                    OutNames.push_back(Id->Name);
                }
                break;
            }
        case ast::ExprKind::Paren:
            scanExprForPacks(ast::cast<ast::ParenExpr>(Expr)->Inner, KnownPacks, OutNames);
            break;
        case ast::ExprKind::Unary:
            scanExprForPacks(ast::cast<ast::UnaryExpr>(Expr)->Operand, KnownPacks, OutNames);
            break;
        case ast::ExprKind::Await:
            scanExprForPacks(ast::cast<ast::AwaitExpr>(Expr)->Operand, KnownPacks, OutNames);
            break;
        case ast::ExprKind::Binary:
            {
                const auto* Bin = ast::cast<ast::BinaryExpr>(Expr);
                scanExprForPacks(Bin->Left, KnownPacks, OutNames);
                scanExprForPacks(Bin->Right, KnownPacks, OutNames);
                break;
            }
        case ast::ExprKind::Range:
            {
                const auto* Rng = ast::cast<ast::RangeExpr>(Expr);
                scanExprForPacks(Rng->Start, KnownPacks, OutNames);
                scanExprForPacks(Rng->End, KnownPacks, OutNames);
                break;
            }
        case ast::ExprKind::TypeTest:
            {
                const auto* Test = ast::cast<ast::TypeTestExpr>(Expr);
                scanExprForPacks(Test->Value, KnownPacks, OutNames);
                scanTypeForPacks(Test->TargetType, KnownPacks, OutNames);
                break;
            }
        case ast::ExprKind::Call:
            {
                const auto* Call = ast::cast<ast::CallExpr>(Expr);
                // packLen(pack) does not expand its direct argument pack.
                if (isPackLenCall(Call))
                {
                    return;
                }
                scanExprForPacks(Call->Callee, KnownPacks, OutNames);
                for (const auto& Arg : Call->Args)
                {
                    if (!Arg.IsPackExpansion)
                    {
                        scanExprForPacks(Arg.Value, KnownPacks, OutNames);
                    }
                }
                break;
            }
        case ast::ExprKind::SubscriptOrGeneric:
            {
                const auto* Sub = ast::cast<ast::SubscriptOrGenericExpr>(Expr);
                scanExprForPacks(Sub->Target, KnownPacks, OutNames);
                for (const auto& Arg : Sub->Args)
                {
                    if (!Arg.IsPackExpansion)
                    {
                        scanExprForPacks(Arg.Value, KnownPacks, OutNames);
                    }
                }
                break;
            }
        case ast::ExprKind::PackIndex:
            {
                const auto* Idx = ast::cast<ast::PackIndexExpr>(Expr);
                // The indexed target pack itself does NOT participate in outer expansion,
                // while packs inside the index expression (e.g. args...[Is]...) DO participate!
                scanExprForPacks(Idx->Index, KnownPacks, OutNames);
                break;
            }
        case ast::ExprKind::MemberAccess:
            scanExprForPacks(ast::cast<ast::MemberAccessExpr>(Expr)->Base, KnownPacks, OutNames);
            break;
        case ast::ExprKind::Tuple:
            for (const auto& Elem : ast::cast<ast::TupleExpr>(Expr)->Elements)
            {
                if (!Elem.IsPackExpansion)
                {
                    scanExprForPacks(Elem.Value, KnownPacks, OutNames);
                }
            }
            break;
        case ast::ExprKind::ArrayLiteral:
            for (const auto& Elem : ast::cast<ast::ArrayLiteralExpr>(Expr)->Elements)
            {
                if (!Elem.IsPackExpansion)
                {
                    scanExprForPacks(Elem.Value, KnownPacks, OutNames);
                }
            }
            break;
        case ast::ExprKind::ArrayRepeat:
            {
                const auto* Rep = ast::cast<ast::ArrayRepeatExpr>(Expr);
                scanExprForPacks(Rep->Value, KnownPacks, OutNames);
                scanExprForPacks(Rep->Count, KnownPacks, OutNames);
                break;
            }
        case ast::ExprKind::MapLiteral:
            for (const auto& Entry : ast::cast<ast::MapLiteralExpr>(Expr)->Entries)
            {
                if (const auto* Kv = Entry.keyValue())
                {
                    scanExprForPacks(Kv->Key, KnownPacks, OutNames);
                    scanExprForPacks(Kv->Value, KnownPacks, OutNames);
                }
                else if (const auto* Spread = Entry.spread())
                {
                    scanExprForPacks(Spread->Value, KnownPacks, OutNames);
                }
            }
            break;
        case ast::ExprKind::UnresolvedSpreadCollection:
            for (const auto& Spread : ast::cast<ast::UnresolvedSpreadCollectionExpr>(Expr)->Spreads)
            {
                scanExprForPacks(Spread.Value, KnownPacks, OutNames);
            }
            break;
        case ast::ExprKind::Splice:
            scanExprForPacks(ast::cast<ast::SpliceExpr>(Expr)->Inner, KnownPacks, OutNames);
            break;
        case ast::ExprKind::DynamicIdent:
            scanExprForPacks(ast::cast<ast::DynamicIdentExpr>(Expr)->NameExpr, KnownPacks, OutNames);
            break;
        case ast::ExprKind::If:
            {
                const auto* IfE = ast::cast<ast::IfExpr>(Expr);
                scanExprForPacks(IfE->Condition, KnownPacks, OutNames);
                scanExprForPacks(IfE->ThenExpr, KnownPacks, OutNames);
                for (const auto& Elif : IfE->ElifBranches)
                {
                    scanExprForPacks(Elif.Condition, KnownPacks, OutNames);
                    scanExprForPacks(Elif.ThenExpr, KnownPacks, OutNames);
                }
                scanExprForPacks(IfE->ElseExpr, KnownPacks, OutNames);
                break;
            }
        case ast::ExprKind::Forward:
            scanExprForPacks(ast::cast<ast::ForwardExpr>(Expr)->Inner, KnownPacks, OutNames);
            break;
        case ast::ExprKind::Comptime:
            scanExprForPacks(ast::cast<ast::ComptimeExpr>(Expr)->Inner, KnownPacks, OutNames);
            break;
        case ast::ExprKind::FuncType:
            scanTypeForPacks(ast::cast<ast::FuncTypeExpr>(Expr)->Type, KnownPacks, OutNames);
            break;
        case ast::ExprKind::New:
            {
                const auto* NewE = ast::cast<ast::NewExpr>(Expr);
                scanExprForPacks(NewE->Placement, KnownPacks, OutNames);
                scanTypeForPacks(NewE->TargetType, KnownPacks, OutNames);
                for (const auto& Arg : NewE->Args)
                {
                    if (!Arg.IsPackExpansion)
                    {
                        scanExprForPacks(Arg.Value, KnownPacks, OutNames);
                    }
                }
                break;
            }
        case ast::ExprKind::SuperCall:
            for (const auto& Arg : ast::cast<ast::SuperCallExpr>(Expr)->Args)
            {
                if (!Arg.IsPackExpansion)
                {
                    scanExprForPacks(Arg.Value, KnownPacks, OutNames);
                }
            }
            break;
        case ast::ExprKind::Lambda:
            {
                const auto* Lam = ast::cast<ast::LambdaExpr>(Expr);
                if (Lam->Captures)
                {
                    for (const auto& Cap : *Lam->Captures)
                    {
                        if (!Cap.IsPackExpansion)
                        {
                            if (Cap.Init != nullptr)
                            {
                                scanExprForPacks(Cap.Init, KnownPacks, OutNames);
                            }
                            else if (Cap.Name.isIdentifier() && KnownPacks.contains(Cap.Name.identifier()))
                            {
                                OutNames.push_back(Cap.Name.identifier());
                            }
                        }
                    }
                }
                for (const auto& Param : Lam->Params)
                {
                    if (const auto* Normal = Param.normal(); Normal != nullptr && !Normal->IsPack)
                    {
                        scanTypeForPacks(Normal->Type, KnownPacks, OutNames);
                        scanExprForPacks(Normal->DefaultValue, KnownPacks, OutNames);
                    }
                }
                scanTypeForPacks(Lam->ReturnType, KnownPacks, OutNames);
                if (Lam->exprBody() != nullptr)
                {
                    scanExprForPacks(Lam->exprBody(), KnownPacks, OutNames);
                }
                else if (const auto* Block = Lam->blockBody())
                {
                    const auto ScanStmt = [&, &Expander = *this](this auto&& Self, const ast::Stmt* Stmt) -> void
                    {
                        INK_RETURN_IF(Stmt == nullptr, );
                        switch (Stmt->getKind())
                        {
                        case ast::StmtKind::Block:
                            for (const ast::Stmt* S : ast::cast<ast::BlockStmt>(Stmt)->Statements)
                            {
                                Self(S);
                            }
                            break;
                        case ast::StmtKind::SpliceBlock:
                            for (const ast::Stmt* S : ast::cast<ast::SpliceBlockStmt>(Stmt)->Statements)
                            {
                                Self(S);
                            }
                            break;
                        case ast::StmtKind::Expr:
                            Expander.scanExprForPacks(ast::cast<ast::ExprStmt>(Stmt)->Expression, KnownPacks, OutNames);
                            break;
                        case ast::StmtKind::Assign:
                            {
                                const auto* Asg = ast::cast<ast::AssignStmt>(Stmt);
                                Expander.scanExprForPacks(Asg->Target, KnownPacks, OutNames);
                                Expander.scanExprForPacks(Asg->Value, KnownPacks, OutNames);
                                break;
                            }
                        case ast::StmtKind::Decl:
                            if (const auto* Var = ast::dynCast<ast::VarDecl>(ast::cast<ast::DeclStmt>(Stmt)->Declaration))
                            {
                                for (const auto& B : Var->Bindings)
                                {
                                    Expander.scanTypeForPacks(B.Type, KnownPacks, OutNames);
                                    Expander.scanExprForPacks(B.Init, KnownPacks, OutNames);
                                }
                            }
                            break;
                        case ast::StmtKind::If:
                            {
                                const auto* IfS = ast::cast<ast::IfStmt>(Stmt);
                                for (const ast::Stmt* IS : IfS->Header.Init.stmts())
                                {
                                    Self(IS);
                                }
                                if (const auto* Var = ast::dynCast<ast::VarDecl>(IfS->Header.Init.decl()))
                                {
                                    for (const auto& B : Var->Bindings)
                                    {
                                        Expander.scanTypeForPacks(B.Type, KnownPacks, OutNames);
                                        Expander.scanExprForPacks(B.Init, KnownPacks, OutNames);
                                    }
                                }
                                Expander.scanExprForPacks(IfS->Header.Condition, KnownPacks, OutNames);
                                Self(IfS->ThenBlock);
                                for (const auto& Elif : IfS->ElifBranches)
                                {
                                    for (const ast::Stmt* IS : Elif.Header.Init.stmts())
                                    {
                                        Self(IS);
                                    }
                                    if (const auto* Var = ast::dynCast<ast::VarDecl>(Elif.Header.Init.decl()))
                                    {
                                        for (const auto& B : Var->Bindings)
                                        {
                                            Expander.scanTypeForPacks(B.Type, KnownPacks, OutNames);
                                            Expander.scanExprForPacks(B.Init, KnownPacks, OutNames);
                                        }
                                    }
                                    Expander.scanExprForPacks(Elif.Header.Condition, KnownPacks, OutNames);
                                    Self(Elif.ThenBlock);
                                }
                                Self(IfS->ElseBlock);
                                break;
                            }
                        case ast::StmtKind::ComptimeIf:
                            {
                                const auto* CIf = ast::cast<ast::ComptimeIfStmt>(Stmt);
                                Expander.scanExprForPacks(CIf->Condition, KnownPacks, OutNames);
                                Self(CIf->ThenBranch.block());
                                Self(CIf->ThenBranch.spliceBlock());
                                for (const auto& Elif : CIf->ElifBranches)
                                {
                                    Expander.scanExprForPacks(Elif.Condition, KnownPacks, OutNames);
                                    Self(Elif.Branch.block());
                                    Self(Elif.Branch.spliceBlock());
                                }
                                if (CIf->ElseBranch)
                                {
                                    Self(CIf->ElseBranch->block());
                                    Self(CIf->ElseBranch->spliceBlock());
                                }
                                break;
                            }
                        case ast::StmtKind::Switch:
                            {
                                const auto* Sw = ast::cast<ast::SwitchStmt>(Stmt);
                                for (const ast::Stmt* IS : Sw->Header.Init.stmts())
                                {
                                    Self(IS);
                                }
                                if (const auto* Var = ast::dynCast<ast::VarDecl>(Sw->Header.Init.decl()))
                                {
                                    for (const auto& B : Var->Bindings)
                                    {
                                        Expander.scanTypeForPacks(B.Type, KnownPacks, OutNames);
                                        Expander.scanExprForPacks(B.Init, KnownPacks, OutNames);
                                    }
                                }
                                Expander.scanExprForPacks(Sw->Header.Condition, KnownPacks, OutNames);
                                for (const auto& Arm : Sw->Arms)
                                {
                                    for (const ast::Expr* Item : Arm.CaseItems)
                                    {
                                        Expander.scanExprForPacks(Item, KnownPacks, OutNames);
                                    }
                                    Self(Arm.Body);
                                }
                                break;
                            }
                        case ast::StmtKind::While:
                            {
                                const auto* W = ast::cast<ast::WhileStmt>(Stmt);
                                Expander.scanExprForPacks(W->Condition, KnownPacks, OutNames);
                                Self(W->Body);
                                break;
                            }
                        case ast::StmtKind::DoWhile:
                            {
                                const auto* DW = ast::cast<ast::DoWhileStmt>(Stmt);
                                Self(DW->Body);
                                Expander.scanExprForPacks(DW->Condition, KnownPacks, OutNames);
                                break;
                            }
                        case ast::StmtKind::For:
                            {
                                const auto* F = ast::cast<ast::ForStmt>(Stmt);
                                if (const auto* In = F->Header.forIn())
                                {
                                    Expander.scanTypeForPacks(In->Type, KnownPacks, OutNames);
                                    Expander.scanExprForPacks(In->Iterable, KnownPacks, OutNames);
                                }
                                else if (const auto* Cl = F->Header.classic())
                                {
                                    for (const ast::Stmt* IS : Cl->Init.stmts())
                                    {
                                        Self(IS);
                                    }
                                    if (const auto* Var = ast::dynCast<ast::VarDecl>(Cl->Init.decl()))
                                    {
                                        for (const auto& B : Var->Bindings)
                                        {
                                            Expander.scanTypeForPacks(B.Type, KnownPacks, OutNames);
                                            Expander.scanExprForPacks(B.Init, KnownPacks, OutNames);
                                        }
                                    }
                                    Expander.scanExprForPacks(Cl->Condition, KnownPacks, OutNames);
                                    for (const ast::Stmt* SS : Cl->StepStmts)
                                    {
                                        Self(SS);
                                    }
                                }
                                Self(F->Body);
                                break;
                            }
                        case ast::StmtKind::ComptimeFor:
                            {
                                const auto* CF = ast::cast<ast::ComptimeForStmt>(Stmt);
                                if (const auto* In = CF->Header.forIn())
                                {
                                    Expander.scanTypeForPacks(In->Type, KnownPacks, OutNames);
                                    Expander.scanExprForPacks(In->Iterable, KnownPacks, OutNames);
                                }
                                Self(CF->Body.block());
                                Self(CF->Body.spliceBlock());
                                break;
                            }
                        case ast::StmtKind::Labeled:
                            Self(ast::cast<ast::LabeledStmt>(Stmt)->Body);
                            break;
                        case ast::StmtKind::ComptimeBlock:
                            Self(ast::cast<ast::ComptimeBlockStmt>(Stmt)->Body);
                            break;
                        case ast::StmtKind::Return:
                            Expander.scanExprForPacks(ast::cast<ast::ReturnStmt>(Stmt)->Value, KnownPacks, OutNames);
                            break;
                        case ast::StmtKind::Defer:
                            Self(ast::cast<ast::DeferStmt>(Stmt)->Body);
                            break;
                        case ast::StmtKind::Yield:
                            Expander.scanExprForPacks(ast::cast<ast::YieldStmt>(Stmt)->Value, KnownPacks, OutNames);
                            break;
                        default:
                            break;
                        }
                    };
                    ScanStmt(Block);
                }
                break;
            }
        default:
            break;
        }
    }

    void PackExpander::scanTypeForPacks(const ast::TypeNode* Node, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutNames) const
    {
        INK_RETURN_IF(Node == nullptr, );
        switch (Node->getKind())
        {
        case ast::TypeKind::Pointer:
            scanTypeForPacks(ast::cast<ast::PointerType>(Node)->Inner, KnownPacks, OutNames);
            break;
        case ast::TypeKind::Reference:
            scanTypeForPacks(ast::cast<ast::ReferenceType>(Node)->Inner, KnownPacks, OutNames);
            break;
        case ast::TypeKind::Named:
            {
                const auto* Named = ast::cast<ast::NamedType>(Node);
                for (std::size_t I = 0U; I < Named->Segments.size(); ++I)
                {
                    const auto& Seg = Named->Segments[I];
                    bool HasPackIndexSuffix = false;
                    for (const auto& Suffix : Seg.Suffixes)
                    {
                        if (const auto* IdxExpr = Suffix.packIndex())
                        {
                            HasPackIndexSuffix = true;
                            scanExprForPacks(IdxExpr, KnownPacks, OutNames);
                        }
                        else if (const auto* Args = Suffix.genericArgs())
                        {
                            for (const auto& Arg : *Args)
                            {
                                if (!Arg.IsPackExpansion)
                                {
                                    scanExprForPacks(Arg.Value, KnownPacks, OutNames);
                                }
                            }
                        }
                    }
                    if (I == 0U && !HasPackIndexSuffix && Seg.name() != nullptr && Seg.name()->isIdentifier())
                    {
                        const core::Name HeadName = Seg.name()->identifier();
                        if (KnownPacks.contains(HeadName))
                        {
                            OutNames.push_back(HeadName);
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
                    if (!Param.IsPackExpansion)
                    {
                        scanTypeForPacks(Param.Type, KnownPacks, OutNames);
                    }
                }
                scanTypeForPacks(Fn->ReturnType, KnownPacks, OutNames);
                break;
            }
        case ast::TypeKind::Paren:
            {
                const auto* Paren = ast::cast<ast::ParenType>(Node);
                scanExprForPacks(Paren->Inner, KnownPacks, OutNames);
                for (const auto& Suffix : Paren->Suffixes)
                {
                    if (const auto* IdxExpr = Suffix.packIndex())
                    {
                        scanExprForPacks(IdxExpr, KnownPacks, OutNames);
                    }
                    else if (const auto* Args = Suffix.genericArgs())
                    {
                        for (const auto& Arg : *Args)
                        {
                            if (!Arg.IsPackExpansion)
                            {
                                scanExprForPacks(Arg.Value, KnownPacks, OutNames);
                            }
                        }
                    }
                }
                break;
            }
        case ast::TypeKind::Error:
            break;
        }
    }

    bool PackExpander::finalizePackMatch(const PackLengthMap& KnownPacks, const std::vector<core::Name>& Found, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span, bool AllowZeroPacks) const
    {
        OutPackNames.clear();
        OutExpandedLen = 0U;
        if (Found.empty())
        {
            if (AllowZeroPacks)
            {
                return true;
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaPackExpansionWithoutPack>(Source, Span);
            return false;
        }

        std::optional<std::size_t> ExpectedLen;
        for (const core::Name Name : Found)
        {
            const auto It = KnownPacks.find(Name);
            if (It == KnownPacks.end())
            {
                continue;
            }
            if (!ExpectedLen.has_value())
            {
                ExpectedLen = It->second;
            }
            else if (*ExpectedLen != It->second)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaPackLengthMismatch>(Source, Span, static_cast<std::uint64_t>(*ExpectedLen), static_cast<std::uint64_t>(It->second));
                return false;
            }
            if (!std::ranges::contains(OutPackNames, Name))
            {
                OutPackNames.push_back(Name);
            }
        }
        OutExpandedLen = ExpectedLen.value_or(0U);
        return true;
    }

    bool PackExpander::collectParticipatingPacks(const ast::Expr* PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span, bool AllowZeroPacks) const
    {
        std::vector<core::Name> Found;
        scanExprForPacks(PatternAst, KnownPacks, Found);
        return finalizePackMatch(KnownPacks, Found, OutPackNames, OutExpandedLen, Source, Span, AllowZeroPacks);
    }

    bool PackExpander::collectParticipatingPacks(const ast::TypeNode* PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const
    {
        std::vector<core::Name> Found;
        scanTypeForPacks(PatternAst, KnownPacks, Found);
        return finalizePackMatch(KnownPacks, Found, OutPackNames, OutExpandedLen, Source, Span, false);
    }

    bool PackExpander::collectParticipatingPacks(const ast::WhereItem& PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const
    {
        std::vector<core::Name> Found;
        scanExprForPacks(PatternAst.Predicate, KnownPacks, Found);
        return finalizePackMatch(KnownPacks, Found, OutPackNames, OutExpandedLen, Source, Span, false);
    }

    bool PackExpander::collectParticipatingPacks(const ast::CaptureItem& PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const
    {
        std::vector<core::Name> Found;
        if (PatternAst.Init != nullptr)
        {
            scanExprForPacks(PatternAst.Init, KnownPacks, Found);
        }
        else if (PatternAst.Name.isIdentifier() && KnownPacks.contains(PatternAst.Name.identifier()))
        {
            Found.push_back(PatternAst.Name.identifier());
        }
        return finalizePackMatch(KnownPacks, Found, OutPackNames, OutExpandedLen, Source, Span, false);
    }

    bool PackExpander::collectParticipatingPacks(const ast::Param& PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const
    {
        std::vector<core::Name> Found;
        if (const auto* Normal = PatternAst.normal())
        {
            scanTypeForPacks(Normal->Type, KnownPacks, Found);
        }
        return finalizePackMatch(KnownPacks, Found, OutPackNames, OutExpandedLen, Source, Span, false);
    }

    bool PackExpander::collectParticipatingPacks(const ast::LambdaParam& PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const
    {
        std::vector<core::Name> Found;
        if (const auto* Normal = PatternAst.normal())
        {
            scanTypeForPacks(Normal->Type, KnownPacks, Found);
        }
        return finalizePackMatch(KnownPacks, Found, OutPackNames, OutExpandedLen, Source, Span, false);
    }

    std::expected<std::size_t, core::Diagnostic> PackExpander::checkPackIndex(std::size_t Length, std::uint64_t Index, core::SourceId Source, core::SourceRange Span) const
    {
        if (Index >= Length)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaPackIndexOutOfBounds>(Span, std::to_string(Index), static_cast<std::uint64_t>(Length)).source(Source).build());
        }
        return static_cast<std::size_t>(Index);
    }

    const ValuePackElement& PackExpander::valuePackElement(const ValuePackBinding& Binding, std::size_t CheckedIndex) const noexcept
    {
        return Binding.Elements[CheckedIndex];
    }
} // namespace ink::sema
