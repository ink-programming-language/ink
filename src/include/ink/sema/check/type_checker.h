#ifndef INK_SEMA_CHECK_TYPE_CHECKER_H
#define INK_SEMA_CHECK_TYPE_CHECKER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/hir/types.h"
#include "ink/sema/check/checked_expr.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/check/overload_resolver.h"
#include "ink/sema/check/switch_checker.h"
#include "ink/sema/check/untyped_numeric.h"
#include "ink/sema/resolve/label_scope_stack.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class TypeResolver;
    class LayoutCalculator;
    class FfiValidator;
    class AttributeResolver;
    struct SemDeclHeader;
    struct SemFunctionDetail;
    struct SemParamDetail;
    struct SemVarDetail;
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
            TypeChecker(SemaSession& Session, TypeResolver& Types, LayoutCalculator& Layouts, FfiValidator& Ffi, AttributeResolver& AttrResolver);

            const hir::HirFuncBody* checkAndLowerFunctionBody(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey = nullptr, core::SourceId TriggerSource = {}, core::SourceRange TriggerSpan = {});
            bool checkDefaultArguments(hir::DefId FuncDef);
            bool checkGlobalVarInit(hir::DefId GlobalDef, hir::HirGlobalVar& OutGlobalVar, const hir::HirFuncBody*& OutDynamicInitBody);
            bool evalComptimeConstDecl(hir::DefId ConstDef, core::SourceId TriggerSource = {}, core::SourceRange TriggerSpan = {});
            std::optional<hir::ConstValId> evalConstantExpr(const frontend::ast::Expr* Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, core::SourceId Source, bool EmitDiag = true, ConstantExprMode Mode = ConstantExprMode::General);

        private:
            struct ComptimeLocal
            {
                    std::optional<hir::ConstValId> Value;
                    std::uint32_t ControlDepth;
            };

            // Only declaration initializers can suspend on another declaration.
            // Completed operands borrow the current frame's scratch HIR.
            struct ConstProgress
            {
                    std::unordered_map<const frontend::ast::Expr*, CheckedExprResult> Completed;
                    std::unordered_map<const frontend::ast::Expr*, hir::TypeId> CastTargets;
                    bool TypeOnly = false;
                    const frontend::ast::Expr* Waiting = nullptr;
                    hir::DefId Dependency;
                    core::SourceId Source;
            };

            struct ActiveFuncState
            {
                    static ActiveFuncState beginFunction(hir::HirBuilder& Builder, const hir::HirFunctionHeader& Header);

                    hir::DefId OwnerDef;
                    ModuleId OwnerModule;
                    core::SourceId Source;
                    hir::TypeId ReturnType;
                    bool IsComptimeOnly = false;
                    bool InDeferBody = false;
                    std::uint32_t NextTargetId = 1U;
                    std::unordered_map<hir::DefId, hir::LocalSlotId, hir::DefIdHash> LocalSlotsByDef;
                    std::uint32_t ControlDepth = 0;
                    std::unordered_map<hir::DefId, ComptimeLocal, hir::DefIdHash> ComptimeLocals;
                    bool Unsupported = false;
                    bool StatementFailed = false;
                    ConstantExprMode ConstantMode = ConstantExprMode::General;
                    std::unordered_map<hir::LocalSlotId, core::SourceRange> LocalBorrowOrigins;
                    hir::CleanupScopeId CurrentCleanup;
                    LabelScopeStack Labels;
                    hir::HirBuilder* Builder = nullptr;
                    ConstProgress* Progress = nullptr;
            };

            template <typename T>
            class ScopedValue final
            {
                public:
                    ScopedValue(T& Slot, T Next) noexcept
                        : Slot(Slot),
                          Previous(std::exchange(Slot, std::move(Next)))
                    {
                    }

                    ~ScopedValue() noexcept
                    {
                        Slot = std::move(Previous);
                    }

                    ScopedValue(const ScopedValue&) = delete;
                    ScopedValue& operator=(const ScopedValue&) = delete;

                private:
                    T& Slot;
                    T Previous;
            };

            struct ScopedSourceAndModule final
            {
                    ActiveFuncState& State;
                    core::SourceId PreviousSource;
                    ModuleId PreviousModule;
                    hir::HirOriginId PreviousOrigin;

                    ScopedSourceAndModule(ActiveFuncState& State, core::SourceId NextSource, ModuleId NextModule, hir::HirOriginId NextOrigin) noexcept
                        : State(State),
                          PreviousSource(State.Source),
                          PreviousModule(State.OwnerModule),
                          PreviousOrigin(State.Builder->currentOrigin())
                    {
                        State.Source = NextSource;
                        State.OwnerModule = NextModule;
                        State.Builder->setCurrentSource(NextSource, NextOrigin);
                    }

                    ~ScopedSourceAndModule() noexcept
                    {
                        State.Source = PreviousSource;
                        State.OwnerModule = PreviousModule;
                        State.Builder->setCurrentSource(PreviousSource, PreviousOrigin);
                    }
            };

            struct ScopedLabelFrame final
            {
                    LabelScopeStack& Stack;
                    bool Active = false;

                    explicit ScopedLabelFrame(LabelScopeStack& Stack, bool Active = true) noexcept
                        : Stack(Stack),
                          Active(Active)
                    {
                    }

                    ~ScopedLabelFrame() noexcept
                    {
                        if (Active)
                        {
                            Stack.pop();
                        }
                    }
            };

            hir::HirOriginId registerDeclOrigin(const SemDeclHeader& Header);
            bool requireConstant(const CheckedExprResult& Value, core::SourceRange Span, std::string_view Description);
            void unsupportedSyntax(core::SourceRange Span, std::string_view Description);
            std::vector<const hir::HirStmt*> checkHeaderInit(const frontend::ast::StmtInit& Init, ScopeId Scope, hir::CleanupScopeId Cleanup);
            const hir::HirExpr* checkStmtCondition(const frontend::ast::Expr* Condition, ScopeId CurrentScope, core::SourceRange StmtSpan);
            const hir::HirBlockStmt* checkBlockStmt(const frontend::ast::BlockStmt* Block, ScopeId ParentScope, hir::CleanupScopeId ParentCleanup, bool CreateNewLexicalScope, std::uint32_t BreakTargetId = 0U, hir::CleanupScopeFlags ScopeFlags = hir::CleanupScopeFlags::None);
            enum class StmtOutcome
            {
                NoRuntimeEffect,
                Emitted,
                Failed,
            };

            StmtOutcome appendStmt(const frontend::ast::Stmt* Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output, const frontend::ast::DeclName* Label = nullptr);
            const hir::HirStmt* lowerRuntimeStmt(const frontend::ast::Stmt* Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerWhileStmt(const frontend::ast::WhileStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerDoWhileStmt(const frontend::ast::DoWhileStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerForStmt(const frontend::ast::ForStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerSwitchStmt(const frontend::ast::SwitchStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerReturnStmt(const frontend::ast::ReturnStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup);
            const hir::HirStmt* lowerJumpStmt(const frontend::ast::Stmt& Stmt, hir::CleanupScopeId CurrentCleanup);
            const hir::HirStmt* lowerDeferStmt(const frontend::ast::DeferStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup);
            const hir::HirStmt* checkIfChain(const frontend::ast::InitExprHeader& Header, const frontend::ast::BlockStmt* ThenBlock, std::span<const frontend::ast::IfStmtElifBranch> Elifs, const frontend::ast::BlockStmt* ElseBlock, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, core::SourceRange Span);
            StmtOutcome checkLocalVarDecl(const frontend::ast::VarDecl& Decl, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& OutStmts);
            std::optional<StmtOutcome> tryAssignComptimeLocal(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope);
            CheckedExprResult checkAssignmentValue(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope, hir::TypeId TargetType);
            enum class ReferenceUse
            {
                Local,
                Argument,
                Return,
            };

            const hir::HirExpr* bindReference(CheckedExprResult Value, hir::TypeId RefType, ReferenceUse Use, core::SourceRange Span);
            bool pushLabelTarget(LabelTargetKind Kind, std::uint32_t TargetId, hir::CleanupScopeId TargetCleanup, std::uint32_t ContinueId, hir::CleanupScopeId ContinueCleanup, const frontend::ast::DeclName* Label, core::SourceRange FallbackSpan);
            std::optional<core::SourceRange> localBorrowOrigin(const hir::HirExpr* Place) const;
            CheckedExprResult callResult(const hir::HirCallDesc& Desc);
            const hir::HirStmt* checkAssignStmt(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup);

            enum class ExprUse
            {
                Value,
                Callee,
                Argument,
                EqualityOperand,
                AddressOf,
            };

            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            CheckedExprResult errorExpr(core::SourceRange Span, ArgumentTypes&&... Args);

            CheckedExprResult checkExpr(const frontend::ast::Expr* Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType = std::nullopt, ExprUse Use = ExprUse::Value);
            CheckedExprResult checkExprImpl(const frontend::ast::Expr* Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use);
            std::optional<hir::ConstValId> evaluateConstantValue(const frontend::ast::Expr* Expr, ScopeId Scope, std::optional<hir::TypeId> ExpectedType, bool EmitDiag);
            CheckedExprResult checkBoolExpr(const frontend::ast::Expr* Expr, ScopeId CurrentScope, core::SourceRange FallbackSpan = {});
            CheckedExprResult buildConstantRvalue(hir::ConstValId Value, core::SourceRange Span);
            bool isNonNullMutablePointer(hir::ConstValId Value) const;
            CheckedExprResult readComptimeValue(hir::ConstValId Value, core::SourceRange Span);
            CheckedExprResult checkUnaryExpr(const frontend::ast::UnaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType);
            CheckedExprResult checkBinaryExpr(const frontend::ast::BinaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use);
            CheckedExprResult buildShift(const frontend::ast::BinaryExpr& Expr, CheckedExprResult Lhs, CheckedExprResult Rhs);
            CheckedExprResult checkCallExpr(const frontend::ast::CallExpr& Expr, ScopeId CurrentScope);
            const hir::HirExpr* materializeArgument(CheckedExprResult Value, const ArgumentPlan& Plan, core::SourceRange Span, hir::AbiKind CallAbi = hir::AbiKind::Ink);
            const hir::HirExpr* evaluateDefaultArgument(const SemDeclHeader& Header, const SemParamDetail& Param);
            bool ensureDefaultChecked(const SemDeclHeader& Header, const SemFunctionDetail& Detail, std::size_t Index);
            CheckedExprResult buildAddressOfResult(CheckedExprResult Place, core::SourceRange Span, std::string_view RvalueMessage);
            CheckedExprResult checkSpecialFormCall(const SpecialFormDescriptor& Form, std::span<const frontend::ast::GenericArg> TypeArgs, std::span<const frontend::ast::Argument> CallArgs, ScopeId CurrentScope, core::SourceRange Span);
            CheckedExprResult checkIfExpr(const frontend::ast::IfExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use);
            const SemVarDetail* requireGlobalDeclType(hir::DefId Def, core::SourceId Source, core::SourceRange Span);
            CheckedExprResult checkResolvedReference(const SemDeclHeader& Header, std::span<const hir::DefId> Decls, const frontend::ast::Expr& Reference, ExprUse Use);
            CheckedExprResult checkIdentifierExpr(const frontend::ast::IdentifierExpr& Expr, ScopeId CurrentScope, ExprUse Use);
            CheckedExprResult checkMemberAccessExpr(const frontend::ast::MemberAccessExpr& Expr, ScopeId CurrentScope, ExprUse Use);

            CheckedExprResult applyConversion(CheckedExprResult Value, hir::TypeId Target, const ConversionAction& Action, core::SourceRange Span);
            CheckedExprResult finalizeUntypedOrConvert(CheckedExprResult Value, std::optional<hir::TypeId> ExpectedType, core::SourceRange Span, bool EmitDiag = true);
            CheckedExprResult landUntypedToDefault(CheckedExprResult Value, core::SourceRange Span, bool EmitDiag = true);
            bool checkArithmeticOperand(frontend::ast::BinaryOpKind Op, hir::TypeId Type, core::SourceRange OpSpan);
            bool checkShiftOperands(hir::TypeId LhsType, CheckedExprResult& Rhs, core::SourceRange OpSpan, core::SourceRange RhsSpan);
            hir::TypeId unifyBranchArmTypes(std::span<const CheckedExprResult> Arms, core::SourceRange Span, hir::TypeId* DeferredConflict);

            static bool isLiteralBoolTrue(const frontend::ast::Expr* Expr) noexcept;

            SemaSession& Session;
            TypeResolver& Types;
            LayoutCalculator& Layouts;
            AttributeResolver& AttrResolver;
            UntypedNumericEvaluator NumEval;
            ConversionChecker Conv;
            OverloadResolver Overloads;
            SwitchChecker Switches;
            std::vector<std::pair<hir::DefId, std::size_t>> CheckingDefaults;
            ActiveFuncState* Active = nullptr;
    };
} // namespace ink::sema

#endif
