#ifndef INK_SEMA_CHECK_TYPE_CHECKER_H
#define INK_SEMA_CHECK_TYPE_CHECKER_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/types.h"
#include "ink/sema/check/checked_expr.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/resolve/label_scope_stack.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class TypeResolver;
    class LayoutCalculator;
    class FfiValidator;
    struct SemDeclHeader;
    struct SemParamDetail;
    struct ArgumentPlan;
    struct SpecialFormDescriptor;

    enum class ConstantExprMode : std::uint8_t
    {
        General,
        AttributeArgument,
    };

    class TypeChecker final
    {
        public:
            TypeChecker(SemaSession& Session, TypeResolver& Types, LayoutCalculator& Layouts, FfiValidator& Ffi);

            const hir::HirFuncBody* checkAndLowerFunctionBody(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey = nullptr, core::SourceId TriggerSource = {}, core::SourceRange TriggerSpan = {});
            bool checkGlobalVarInit(hir::DefId GlobalDef, hir::HirGlobalVar& OutGlobalVar, const hir::HirFuncBody*& OutDynamicInitBody);
            bool evalComptimeConstDecl(hir::DefId ConstDef);
            std::optional<hir::ConstValId> evalConstantExpr(const frontend::ast::Expr* Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, core::SourceId Source, bool EmitDiag = true, ConstantExprMode Mode = ConstantExprMode::General);

        private:
            struct ActiveFuncState
            {
                    hir::DefId OwnerDef;
                    ModuleId OwnerModule;
                    core::SourceId Source;
                    hir::TypeId ReturnType;
                    bool IsComptimeOnly = false;
                    bool IsNoReturn = false;
                    bool InDeferBody = false;
                    std::uint32_t NextTargetId = 1U;
                    std::unordered_map<hir::DefId, hir::LocalSlotId, hir::DefIdHash> LocalSlotsByDef;
                    std::unordered_map<hir::DefId, hir::ConstValId, hir::DefIdHash> LocalConstants;
                    bool Unsupported = false;
                    bool StatementFailed = false;
                    ConstantExprMode ConstantMode = ConstantExprMode::General;
                    std::unordered_map<std::uint32_t, core::SourceRange> LocalBorrowOrigins;
                    std::vector<const frontend::ast::Expr*> EvaluatingDefaults;
                    hir::CleanupScopeId CurrentCleanup;
                    LabelScopeStack Labels;
                    hir::HirBuilder* Builder = nullptr;
            };

            hir::HirOriginId registerDeclOrigin(const SemDeclHeader& Header);
            void unsupportedSyntax(core::SourceRange Span, std::string_view Description);
            std::vector<const hir::HirStmt*> checkHeaderInit(const frontend::ast::StmtInit& Init, ScopeId Scope, hir::CleanupScopeId Cleanup);
            const hir::HirBlockStmt* checkBlockStmt(const frontend::ast::BlockStmt* Block, ScopeId ParentScope, hir::CleanupScopeId ParentCleanup, bool CreateNewLexicalScope, std::uint32_t BreakTargetId = 0U);
            enum class StmtOutcome
            {
                NoRuntimeEffect,
                Emitted,
                Failed,
            };

            StmtOutcome appendStmt(const frontend::ast::Stmt* Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output, const frontend::ast::DeclName* Label = nullptr);
            const hir::HirStmt* lowerRuntimeStmt(const frontend::ast::Stmt* Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* checkIfChain(const frontend::ast::InitExprHeader& Header, const frontend::ast::BlockStmt* ThenBlock, std::span<const frontend::ast::IfStmtElifBranch> Elifs, const frontend::ast::BlockStmt* ElseBlock, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, core::SourceRange Span);
            void checkLocalVarDecl(const frontend::ast::VarDecl& Decl, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& OutStmts);
            enum class ReferenceUse
            {
                Local,
                Argument,
                Return,
            };

            const hir::HirExpr* bindReference(CheckedExprResult Value, hir::TypeId RefType, ReferenceUse Use, core::SourceRange Span);
            std::optional<core::SourceRange> localBorrowOrigin(const hir::HirExpr* Place) const;
            CheckedExprResult callResult(const hir::HirCallDesc& Desc, bool IsDivergent);
            const hir::HirStmt* checkAssignStmt(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup);

            enum class ExprUse
            {
                Value,
                Callee,
                Argument,
            };

            CheckedExprResult checkExpr(const frontend::ast::Expr* Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType = std::nullopt, ExprUse Use = ExprUse::Value);
            CheckedExprResult checkUnaryExpr(const frontend::ast::UnaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType);
            CheckedExprResult checkBinaryExpr(const frontend::ast::BinaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType);
            CheckedExprResult checkCallExpr(const frontend::ast::CallExpr& Expr, ScopeId CurrentScope);
            const hir::HirExpr* materializeArgument(CheckedExprResult Value, const ArgumentPlan& Plan, core::SourceRange Span);
            const hir::HirExpr* evaluateDefaultArgument(const SemDeclHeader& Header, const SemParamDetail& Param);
            std::optional<CheckedExprResult> tryCheckSpecialForm(const frontend::ast::CallExpr& Expr, ScopeId CurrentScope);
            CheckedExprResult checkSpecialFormCall(const SpecialFormDescriptor& Form, std::span<const frontend::ast::GenericArg> TypeArgs, std::span<const frontend::ast::Argument> CallArgs, ScopeId CurrentScope, core::SourceRange Span);
            CheckedExprResult checkIfExpr(const frontend::ast::IfExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use);
            CheckedExprResult checkResolvedReference(const SemDeclHeader& Header, std::span<const hir::DefId> Decls, core::SourceRange Span, bool AllowOverloadSet);
            CheckedExprResult checkIdentifierExpr(const frontend::ast::IdentifierExpr& Expr, ScopeId CurrentScope, bool AllowOverloadSet);
            CheckedExprResult checkMemberAccessExpr(const frontend::ast::MemberAccessExpr& Expr, ScopeId CurrentScope, bool AllowOverloadSet);

            CheckedExprResult applyConversion(CheckedExprResult Value, hir::TypeId Target, const ConversionAction& Action, core::SourceRange Span);
            CheckedExprResult finalizeUntypedOrConvert(CheckedExprResult Value, std::optional<hir::TypeId> ExpectedType, core::SourceRange Span, bool EmitDiag = true);
            CheckedExprResult landUntypedToDefault(CheckedExprResult Value, core::SourceRange Span, bool EmitDiag = true);
            bool checkArithmeticOperand(frontend::ast::BinaryOpKind Op, hir::TypeId Type, core::SourceRange OpSpan);
            bool checkShiftOperands(hir::TypeId LhsType, CheckedExprResult& Rhs, core::SourceRange OpSpan, core::SourceRange RhsSpan);
            hir::TypeId unifyBranchTypes(const CheckedExprResult& Left, const CheckedExprResult& Right, core::SourceRange Span);

            static bool isLiteralBoolTrue(const frontend::ast::Expr* Expr) noexcept;

            SemaSession& Session;
            TypeResolver& Types;
            LayoutCalculator& Layouts;
            FfiValidator& Ffi;
            ActiveFuncState* Active = nullptr;
    };
} // namespace ink::sema

#endif
