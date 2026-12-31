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
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/resolve/label_scope_stack.h"
#include "ink/sema/session/query_key.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstdint>
#include <functional>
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
    class ComptimeEvaluator;
    class TemplateInstantiator;
    enum class MaterializeTargetKind : std::uint8_t;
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
            TypeChecker(SemaSession& Session, TypeResolver& Types, LayoutCalculator& Layouts, FfiValidator& Ffi, AttributeResolver& AttrResolver, ComptimeEvaluator* Evaluator = nullptr);

            using LocalFunctionHandler = std::function<bool(hir::DefId, const frontend::ast::FuncDecl&, ScopeId, HygieneId)>;
            void setLocalFunctionHandler(LocalFunctionHandler Handler)
            {
                HandleLocalFunction = std::move(Handler);
            }

            using LocalDeclHandler = std::function<bool(hir::DefId, const frontend::ast::Decl&, ScopeId, HygieneId, const hir::MonomorphKey*)>;
            void setLocalDeclHandler(LocalDeclHandler Handler)
            {
                HandleLocalDecl = std::move(Handler);
            }

            void setMemberBindingObserver(MemberBindingObserver* Observer) noexcept
            {
                MemberObserver = Observer;
            }

            void setInstantiator(TemplateInstantiator* NewInstantiator, std::function<void(hir::DefId, const hir::MonomorphKey*, core::SourceId, core::SourceRange)> EnqueueFn = {}) noexcept
            {
                Instantiator = NewInstantiator;
                Overloads.setInstantiator(NewInstantiator);
                EnqueueInstantiation = std::move(EnqueueFn);
            }

            bool verifyConstructorDelegation(std::span<const hir::DefId> Declarations);
            const hir::HirFuncBody* checkAndLowerFunctionBody(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey = nullptr, core::SourceId TriggerSource = {}, core::SourceRange TriggerSpan = {});
            hir::TypeId checkDefinitionExpression(const frontend::ast::Expr* Expr, ScopeId Scope, core::SourceId Source, hir::TypeId Expected);
            bool expandDeclarationFor(const frontend::ast::ForHeader& Header, ScopeId Parent, HygieneId Hygiene, core::SourceId Source, const std::function<bool(ScopeId)>& Visit);
            bool executeComptimeBlockDecl(const StaticValidationItem& Item, const hir::MonomorphKey* InstanceKey = nullptr);
            bool checkDefaultArguments(hir::DefId FuncDef);
            bool checkFieldDefault(hir::DefId FieldDef, const hir::MonomorphKey* InstanceKey = nullptr);
            std::optional<bool> queryProtocol(ProtocolOpKind Op, hir::TypeId Type, ModuleId From, ModuleId TemplateDefinition = {}, core::SourceId Source = {}, core::SourceRange Span = {});
            bool checkGlobalVarInit(hir::DefId GlobalDef, hir::HirGlobalVar& OutGlobalVar, const hir::HirFuncBody*& OutDynamicInitBody, const hir::MonomorphKey* InstanceKey = nullptr);
            bool evalComptimeConstDecl(hir::DefId ConstDef, core::SourceId TriggerSource = {}, core::SourceRange TriggerSpan = {}, const hir::MonomorphKey* InstanceKey = nullptr);
            bool isStaticGlobalSource(hir::DefId Def, const hir::MonomorphKey* Instance, core::SourceRange Span = {});
            std::optional<hir::ConstValId> evalConstantExpr(const frontend::ast::Expr* Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, core::SourceId Source, bool EmitDiag = true, ConstantExprMode Mode = ConstantExprMode::General, bool* Overflow = nullptr);

        private:
            struct ComptimeLocal
            {
                    std::optional<hir::ConstValId> Value;
                    std::uint32_t ControlDepth;
                    bool Persistent = false;
                    std::optional<hir::ConstValId> BorrowedAddress;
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

            struct RequiredStaticSource
            {
                    hir::DefId Def;
                    core::SourceId Source;
                    core::SourceRange Span;
            };

            struct LambdaReturnCollector
            {
                    bool HasVoidReturn = false;
                    std::vector<CheckedExprResult> NonVoidReturns;
            };

            struct ComptimeJumpSignal
            {
                    bool IsContinue = false;
                    std::uint32_t TargetLoopId = 0U;
            };

            struct DefaultCaptureContext
            {
                    ScopeId Scope;
                    std::span<const hir::HirExpr* const> Fields;
            };

            struct LambdaDraft
            {
                    hir::DefId Def;
                    std::vector<LambdaDraft> Nested;
            };

            struct SplicedExpression
            {
                    HygieneId Hygiene;
                    HygieneId CallSite;
                    ExpansionPoint Point;
            };

            struct ActiveFuncState
            {
                    static ActiveFuncState beginFunction(hir::HirBuilder& Builder, const hir::HirFunctionHeader& Header, std::optional<hir::HirCoroutineInfo> Coroutine = std::nullopt);

                    hir::DefId OwnerDef;
                    const hir::MonomorphKey* InstanceKey = nullptr;
                    ModuleId OwnerModule;
                    std::optional<ModuleId> ExtensionDefinitionModule;
                    core::SourceId Source;
                    HygieneId CurrentHygiene;
                    HygieneId CurrentCallSiteHygiene;
                    std::unordered_map<const frontend::ast::Expr*, SplicedExpression> SplicedExpressions;
                    hir::TypeId ReturnType;
                    std::optional<hir::HirCoroutineInfo> Coroutine;
                    hir::LocalSlotId ReceiverSlot;
                    hir::TypeId ReceiverType;
                    DefaultCaptureContext DefaultCaptures;
                    hir::LocalSlotId ClosureEnvSlot;
                    hir::TypeId ClosureEnvType;
                    std::span<const hir::FieldMeta> ClosureFields;
                    LambdaDraft* EnclosingLambda = nullptr;
                    std::size_t NextLambda = 0;
                    std::vector<ExpansionPoint> ExpressionExpansion;
                    std::optional<std::uint32_t> ClosureSelfCaptureIndex;
                    std::unordered_map<hir::DefId, std::uint32_t, hir::DefIdHash> ClosureCaptureFieldByDef;
                    LambdaReturnCollector* InferReturnCollector = nullptr;
                    bool IsSpeculative = false;
                    const frontend::ast::CallExpr* Delegation = nullptr;
                    const frontend::ast::SuperCallExpr* SuperCall = nullptr;
                    bool InDelegationArgs = false;
                    bool IsComptimeOnly = false;
                    bool IsExpansionConstant = false;
                    bool* RuntimeIterationDependency = nullptr;
                    std::string_view ExpansionConstantContext;
                    bool IsScratchComptimeBuilder = false;
                    bool InDeferBody = false;
                    std::optional<ComptimeJumpSignal> PendingComptimeJump;
                    std::uint32_t NextTargetId = 1U;
                    std::unordered_map<hir::DefId, hir::LocalSlotId, hir::DefIdHash> LocalSlotsByDef;
                    std::unordered_map<hir::DefId, hir::ForwardMode, hir::DefIdHash> ForwardParamModes;
                    std::vector<hir::LocalSlotId> AllocatedParamSlots;
                    std::vector<hir::TypeId> AllocatedParamTypes;
                    std::vector<std::optional<hir::ForwardMode>> AllocatedParamForwardModes;
                    bool IsMoveAssignWrapper = false;
                    std::unordered_map<core::Name, ValuePackBinding> ValuePacks;
                    std::uint32_t ControlDepth = 0;
                    std::unordered_map<hir::DefId, ComptimeLocal, hir::DefIdHash> ComptimeLocals;
                    std::unordered_map<hir::DefId, hir::LocalSlotId, hir::DefIdHash> OriginalSlots;
                    bool Unsupported = false;
                    bool StatementFailed = false;
                    ConstantExprMode ConstantMode = ConstantExprMode::General;
                    std::unordered_map<hir::LocalSlotId, core::SourceRange> LocalBorrowOrigins;
                    std::unordered_map<const hir::HirExpr*, hir::StmtTemporaryCleanup> ExpressionTemporaries;
                    hir::CleanupScopeId CurrentCleanup;
                    hir::CleanupScopeId ScrutineeCleanup;
                    LabelScopeStack Labels;
                    hir::HirBuilder* Builder = nullptr;
                    ConstProgress* Progress = nullptr;
                    // Shared by nested array folds, including a resumed declaration.
                    std::optional<std::uint64_t> SpreadSteps;
                    bool SkipSpreadExpansion = false;
                    // Owned by the global initializer's draft. These are
                    // qualification edges, not requests to evaluate a value.
                    std::vector<RequiredStaticSource>* RequiredSources = nullptr;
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

            class ScopedExpressionExpansion final
            {
                public:
                    ScopedExpressionExpansion(ActiveFuncState& State, ExpansionPoint Point)
                        : Chain(State.ExpressionExpansion)
                    {
                        Chain.push_back(Point);
                    }

                    ~ScopedExpressionExpansion()
                    {
                        Chain.pop_back();
                    }

                    ScopedExpressionExpansion(const ScopedExpressionExpansion&) = delete;
                    ScopedExpressionExpansion& operator=(const ScopedExpressionExpansion&) = delete;

                private:
                    std::vector<ExpansionPoint>& Chain;
            };

            ModuleId expressionModule() const;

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

            struct GlobalInitCandidate;
            bool checkAndLowerGlobalInit(GlobalInitCandidate& Candidate, const SemDeclHeader& Header);
            static hir::HirBuilder::OriginResolver originRegistrar(SemaSession& Session);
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
            StmtOutcome appendComptimeIfStmt(const frontend::ast::ComptimeIfStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output);
            bool expandComptimeHeader(const frontend::ast::ForHeader& Header, ScopeId Parent, const std::function<bool(ScopeId)>& Visit, CheckedExprResult* RuntimeSource);
            bool closeComptimeScope(ScopeId Scope, std::uint32_t Epoch);
            bool bindComptimeLocal(hir::DefId Def, hir::TypeId Type, bool Mutable, std::optional<hir::ConstValId> Value, core::SourceRange Span);
            CheckedExprResult readComptimeLocal(hir::DefId Def, core::SourceRange Span, bool BorrowOriginal = false);
            bool executeComptimeSimple(const frontend::ast::Stmt* Stmt, ScopeId Scope);
            StmtOutcome appendComptimeForStmt(const frontend::ast::ComptimeForStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output, const frontend::ast::DeclName* Label);
            StmtOutcome appendComptimeBlockStmt(const frontend::ast::ComptimeBlockStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup);
            StmtOutcome appendComptimeJumpStmt(const frontend::ast::Stmt& Stmt, bool IsContinue, const frontend::ast::DeclName& Label);
            CheckedExprResult checkQuoteExpr(const frontend::ast::QuoteExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType);
            std::optional<ComptimeValue> resolveSpliceConstant(const frontend::ast::SpliceExpr& Splice, ScopeId CurrentScope);
            std::optional<ResolvedDynamicIdent> resolveDynamicIdent(const frontend::ast::DynamicIdentExpr& Dyn, bool AllowReflectionInfo, ScopeId CurrentScope);
            StmtOutcome appendSpliceStmtItem(const frontend::ast::SpliceExpr& Splice, bool IsPackExpansion, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output, core::SourceRange Span);
            std::optional<hir::ConstValId> evalExpansionConstant(const frontend::ast::Expr* Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, std::string_view ContextDesc);
            const hir::HirStmt* lowerRuntimeStmt(const frontend::ast::Stmt* Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerWhileStmt(const frontend::ast::WhileStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerDoWhileStmt(const frontend::ast::DoWhileStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerForStmt(const frontend::ast::ForStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerForInStmt(const frontend::ast::ForStmt& Stmt, const frontend::ast::ForInHeader& Header, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerForAwaitStmt(const frontend::ast::ForStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            CheckedExprResult buildGeneratorNextCall(const hir::HirExpr* Receiver, core::SourceRange Span);
            const hir::HirStmt* lowerSwitchStmt(const frontend::ast::SwitchStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label);
            const hir::HirStmt* lowerReturnStmt(const frontend::ast::ReturnStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup);
            const hir::HirStmt* checkYieldStmt(const frontend::ast::YieldStmt& Stmt, ScopeId Scope);
            CheckedExprResult checkAwaitExpr(const frontend::ast::AwaitExpr& Expr, ScopeId Scope);
            bool ensureCoroutineConstructor(hir::ResolvedMethodRef Ctor, hir::TypeId Handle, const SemDeclHeader& Origin);
            const hir::HirStmt* lowerJumpStmt(const frontend::ast::Stmt& Stmt, hir::CleanupScopeId CurrentCleanup);
            const hir::HirStmt* lowerDeferStmt(const frontend::ast::DeferStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup);
            const hir::HirStmt* checkIfChain(const frontend::ast::InitExprHeader& Header, const frontend::ast::BlockStmt* ThenBlock, std::span<const frontend::ast::IfStmtElifBranch> Elifs, const frontend::ast::BlockStmt* ElseBlock, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, core::SourceRange Span);
            bool publishLocal(const frontend::ast::VarDecl& Decl, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::uint32_t StmtOrder, core::Name VarName, core::SourceRange Span, core::SourceRange NameSpan, hir::TypeId FinalType, const hir::HirExpr* InitHir, bool Initialized, std::optional<hir::ConstValId> ComptimeVal, std::vector<const hir::HirStmt*>& OutStmts, bool UseCallSiteHygiene = false);
            bool checkTupleBinding(const frontend::ast::VarDecl& Decl, const frontend::ast::VarBinding& Binding, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::uint32_t StmtOrder, std::vector<const hir::HirStmt*>& OutStmts, const CheckedExprResult* IteratorItem = nullptr);
            StmtOutcome checkLocalVarDecl(const frontend::ast::VarDecl& Decl, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& OutStmts);
            std::optional<StmtOutcome> tryAssignComptimeLocal(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope);
            bool usesCompoundProtocol(frontend::ast::AssignOpKind Op, hir::TypeId TargetType) const;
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
            const hir::HirStmt* checkTupleAssignment(const frontend::ast::AssignStmt& Stmt, const frontend::ast::TupleExpr& Target, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup);

            enum class ExprUse
            {
                Value,
                Callee,
                Argument,
                EqualityOperand,
                AddressOf,
                TypeOperand,
            };

            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            CheckedExprResult errorExpr(core::SourceRange Span, ArgumentTypes&&... Args);

            CheckedExprResult checkExpr(const frontend::ast::Expr* Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType = std::nullopt, ExprUse Use = ExprUse::Value);
            CheckedExprResult checkExprImpl(const frontend::ast::Expr* Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use);
            CheckedExprResult checkRangeExpr(const frontend::ast::RangeExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType);
            std::optional<hir::TypeId> expectedRangeTypeForElement(const frontend::ast::Expr* Expr, hir::TypeId ElementType, ScopeId CurrentScope);
            void ensureConcreteFuncSignature(hir::DefId Def);
            std::optional<hir::ConstValId> evaluateHirWithComptime(const CheckedExprResult& Checked, core::SourceRange Span, bool EmitDiag, bool MaterializeForRuntime, MaterializeTargetKind TargetKind);
            std::optional<hir::ConstValId> evaluateConstantValue(const frontend::ast::Expr* Expr, ScopeId Scope, std::optional<hir::TypeId> ExpectedType, bool EmitDiag, bool* Overflow = nullptr);
            CheckedExprResult checkBoolExpr(const frontend::ast::Expr* Expr, ScopeId CurrentScope, core::SourceRange FallbackSpan = {});
            CheckedExprResult buildConstantRvalue(hir::ConstValId Value, core::SourceRange Span);
            bool isNonNullMutablePointer(hir::ConstValId Value) const;
            CheckedExprResult readComptimeValue(hir::ConstValId Value, core::SourceRange Span, MaterializeTargetKind Target);
            CheckedExprResult checkUnaryExpr(const frontend::ast::UnaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType);
            CheckedExprResult checkBinaryExpr(const frontend::ast::BinaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use);
            CheckedExprResult buildShift(const frontend::ast::BinaryExpr& Expr, CheckedExprResult Lhs, CheckedExprResult Rhs);
            struct BoundCall
            {
                    hir::HirCallDesc Desc;
                    std::vector<const hir::HirExpr*> Arguments;
                    std::vector<std::uint32_t> ParamMap;
                    std::vector<std::uint32_t> Variadic;
            };

            static bool isAggregateLiteral(const frontend::ast::Expr* Value);
            static bool sameRefModifier(frontend::ast::RefModifierKind Mod, const hir::SemType& ExpectedParam) noexcept;
            static bool isLambdaWithInferredTypes(const frontend::ast::Expr* Expr) noexcept;
            CheckedExprResult checkLambdaExpr(const frontend::ast::LambdaExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, std::span<const CheckedExprResult> IifeArgs = {}, std::span<const frontend::ast::Argument> IifeSyntax = {}, bool IsIife = false);
            hir::TypeId argumentValueType(hir::TypeId Parameter) const;
            CheckedExprResult probeLiteral(const frontend::ast::Expr* Value, ScopeId CurrentScope, std::optional<hir::TypeId> Expected);
            bool probeArgument(const frontend::ast::Argument& Arg, ScopeId Scope, CheckedExprResult& Out, std::optional<CheckedExprResult> Single = std::nullopt);
            std::optional<ConversionPlan> matchLiteral(const frontend::ast::Argument& Arg, const CheckedExprResult& Independent, ScopeId Scope, hir::TypeId Parameter);
            bool replayLiteral(const frontend::ast::Argument& Arg, CheckedExprResult& Value, ScopeId Scope, const ArgumentPlan& Plan);
            bool bindCallArguments(BoundCall& Call, std::string_view Name, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> Args, ScopeId CurrentScope, core::SourceRange Span, const hir::HirExpr* ReceiverOrCallee, const hir::SemFuncSig* Indirect, std::optional<CheckedExprResult> Single = std::nullopt, bool BypassVirtualDispatch = false, bool ExplicitCalleeMove = false, std::span<const std::vector<hir::DefId>> FallbackLayers = {}, const GenericCallContext* GenericCtx = nullptr);
            void enqueueIfInstantiated(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceRange Span);
            CheckedExprResult checkForwardExpr(const frontend::ast::ForwardExpr& Expr, ScopeId CurrentScope);
            ScopeId createPackElementScope(ScopeId Parent, std::span<const core::Name> Names, std::size_t Index, core::SourceRange Span);
            void bindPackElement(hir::DefId Def, const ValuePackElement& Element);
            CheckedExprResult readPackElement(const ValuePackElement& Element, core::SourceRange Span);
            CheckedExprResult checkPackIndexExpr(const frontend::ast::PackIndexExpr& Expr, ScopeId CurrentScope);
            CheckedExprResult instantiateExplicitFuncValue(std::span<const hir::DefId> Candidates, std::span<const frontend::ast::GenericArg> ExplicitArgs, ScopeId CurrentScope, const hir::MonomorphKey* DefaultHostInstance, const CandidateHosts* HostInstances, core::SourceRange Span);
            CheckedExprResult instantiateExpectedFuncValue(std::span<const hir::DefId> Candidates, hir::TypeId ExpectedFuncType, ScopeId CurrentScope, const hir::MonomorphKey* DefaultHostInstance, core::SourceRange Span);
            CheckedExprResult checkCallExpr(const frontend::ast::CallExpr& Expr, ScopeId CurrentScope, std::optional<CheckedExprResult> BoundCallee = std::nullopt, std::optional<hir::TypeId> ExpectedType = std::nullopt);
            const hir::HirExpr* buildWrapReceiverArg(const SemFunctionDetail& OrigDetail, core::SourceRange Span);
            struct WrapTarget
            {
                    hir::DefId Def;
                    const SemDeclHeader* Header = nullptr;
                    const hir::MonomorphKey* Instance = nullptr;
                    const SemFunctionDetail* Detail = nullptr;
            };

            WrapTarget resolveWrapTarget(const CodeFragmentRecord& Frag, core::SourceRange Span);
            CheckedExprResult checkWrapOriginalCallExpr(const CodeFragmentRecord& Frag, core::SourceRange Span);
            CheckedExprResult checkWrapDirectCallExpr(const CodeFragmentRecord& Frag, const frontend::ast::CallExpr& Expr, ScopeId CurrentScope);
            CheckedExprResult checkTypeTestExpr(const frontend::ast::TypeTestExpr& Expr, ScopeId CurrentScope);
            CheckedExprResult checkSuperMemberExpr(const frontend::ast::SuperMemberExpr& Expr, ScopeId CurrentScope, ExprUse Use);
            CheckedExprResult checkSuperCallExpr(const frontend::ast::SuperCallExpr& Expr, ScopeId CurrentScope);
            bool emitImplicitSuperCall(hir::TypeId DerivedType, hir::TypeId BaseType, core::SourceRange Span, std::vector<const hir::HirStmt*>& Statements);
            std::optional<CheckedExprResult> checkNullableExpr(const frontend::ast::Expr* Expr, ScopeId Scope, std::optional<hir::TypeId> Expected);
            const hir::HirExpr* materializeArgument(CheckedExprResult Value, const ArgumentPlan& Plan, core::SourceRange Span, hir::AbiKind CallAbi = hir::AbiKind::Ink);
            const hir::HirExpr* evaluateDefaultArgument(const SemDeclHeader& Header, const SemParamDetail& Param, const hir::HirExpr* Environment = nullptr);
            bool ensureDefaultChecked(const SemDeclHeader& Header, const SemFunctionDetail& Detail, std::size_t Index, const hir::HirExpr* Environment = nullptr);
            bool checkDefaultInDraft(const SemDeclHeader& Header, std::size_t Index, core::SourceRange Span, hir::HirFunctionHeader Draft, const std::function<const hir::HirExpr*()>& Evaluate);
            CheckedExprResult buildAddressOfResult(CheckedExprResult Place, core::SourceRange Span, std::string_view RvalueMessage);
            CheckedExprResult checkSpecialFormCall(const SpecialFormDescriptor& Form, std::span<const frontend::ast::GenericArg> TypeArgs, std::span<const frontend::ast::Argument> CallArgs, ScopeId CurrentScope, core::SourceRange Span);
            CheckedExprResult checkIfExpr(const frontend::ast::IfExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use);
            const SemVarDetail* requireGlobalDeclType(hir::DefId Def, core::SourceId Source, core::SourceRange Span, const hir::MonomorphKey* InstanceKey = nullptr);
            CheckedExprResult checkResolvedReference(const SemDeclHeader& Header, std::span<const hir::DefId> Decls, const frontend::ast::Expr& Reference, ExprUse Use, const hir::MonomorphKey* InstanceKey = nullptr);
            CheckedExprResult checkIdentifierExpr(const frontend::ast::IdentifierExpr& Expr, ScopeId CurrentScope, ExprUse Use);
            CheckedExprResult evaluateFieldDefault(const SemDeclHeader& Header, const SemVarDetail& Detail);
            CheckedExprResult replayFieldDefault(hir::DefId FieldDef, const hir::MonomorphKey* InstanceKey = nullptr);
            bool emitFieldDefaults(std::vector<const hir::HirStmt*>& Statements);
            struct NewDestination
            {
                    hir::TypeId PointerType;
                    const hir::HirExpr* Address = nullptr;
                    bool IsDirectUnionFieldAddr = false;
            };

            bool expandPackArguments(std::span<const frontend::ast::Argument> RawInputArgs, ScopeId CurrentScope, std::vector<frontend::ast::Argument>& ExpandedArgsStorage, std::vector<CheckedExprResult>& PrecheckedPackArgs, std::vector<bool>& IsPrecheckedPackArg);
            CheckedExprResult checkAggregateConstruction(hir::TypeId Type, std::span<const frontend::ast::Argument> Args, ScopeId Scope, core::SourceRange Span, bool Delegated = false, const NewDestination* New = nullptr, bool IsBaseSubobject = false);
            CheckedExprResult buildNewResult(const NewDestination& New, const hir::ConstructPlan& Plan, std::span<const hir::HirExpr* const> Values, std::span<const std::uint32_t> Map, core::SourceRange Span);
            CheckedExprResult checkNewExpr(const frontend::ast::NewExpr& Expr, ScopeId Scope);
            CheckedExprResult checkBufferCall(const SpecialFormDescriptor& Form, const frontend::ast::GenericArg& TypeArg, const frontend::ast::Argument& ValueArg, ScopeId Scope, core::SourceRange Span);
            CheckedExprResult checkDeleteExpr(const frontend::ast::UnaryExpr& Expr, ScopeId Scope);
            CheckedExprResult checkFieldOrMethod(CheckedExprResult Base, const frontend::ast::MemberAccessExpr& Expr, ScopeId CurrentScope, ExprUse Use, bool IsSuper = false);
            CheckedExprResult checkPointerMethod(const CheckedExprResult& Callee, CheckedExprResult::PointerMethod Method, const frontend::ast::CallExpr& Expr, ScopeId Scope);
            void registerSlotDrop(hir::LocalSlotId Slot, hir::TypeId Type, hir::CleanupScopeId Scope, core::SourceRange Span);
            CheckedExprResult checkMemberAccessExpr(const frontend::ast::MemberAccessExpr& Expr, ScopeId CurrentScope, ExprUse Use);
            CheckedExprResult checkArrayLiteral(const frontend::ast::Expr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType);
            CheckedExprResult checkBuilderLiteral(const frontend::ast::Expr& Expr, ScopeId CurrentScope, hir::TypeId Target);
            CheckedExprResult checkTupleLiteral(const frontend::ast::TupleExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType);
            bool expandExprSpliceSequence(const frontend::ast::SpliceExpr& Splice, ScopeId CurrentScope, core::SourceRange Span, std::vector<const frontend::ast::Expr*>& OutExprs);
            std::vector<hir::StmtTemporaryCleanup> statementTemporaries(const hir::HirExpr* Value, const hir::HirExpr* Next = nullptr) const;
            const hir::HirExpr* initializeProjection(const hir::HirExpr* Projection, core::SourceRange Span);
            const hir::HirExpr* initializeOwnedValue(const CheckedExprResult& Value, core::SourceRange Span);
            bool isCopyConstructible(hir::TypeId Type, core::SourceRange Span);
            std::optional<bool> checkProtocol(const QueryKey& Key, core::SourceId Source, core::SourceRange Span);
            std::optional<bool> checkComparisonProtocol(const QueryKey& Key, std::string_view Name, core::SourceId Source, core::SourceRange Span);
            CheckedExprResult checkIndexedExpr(const frontend::ast::SubscriptOrGenericExpr& Expr, ScopeId CurrentScope, std::optional<CheckedExprResult> BoundBase = std::nullopt, ExprUse Use = ExprUse::Value);
            CheckedExprResult checkBuiltinIndex(const frontend::ast::SubscriptOrGenericExpr& Expr, ScopeId CurrentScope, CheckedExprResult Base);
            CheckedExprResult::OverloadSet lookupInstanceMethods(const CheckedExprResult& Base, core::Name Name, core::SourceRange Span, hir::DefId* HiddenPrivateOut = nullptr, bool* ExplicitImplHitOut = nullptr, CandidateHosts* HostInstancesOut = nullptr);
            CheckedExprResult::OverloadSet lookupMethods(const CheckedExprResult& Base, core::Name Name, core::SourceRange Span, bool Static, hir::DefId* HiddenPrivateOut = nullptr, bool* ExplicitImplHitOut = nullptr, CandidateHosts* HostInstancesOut = nullptr);
            enum class ExtendLookupKind : std::uint8_t
            {
                InstanceMethod,
                StaticMethod,
                QualifiedMethod,
            };
            std::vector<CheckedExprResult::OverloadSet> lookupExtendLayers(hir::TypeId StaticType, hir::PlaceCategory RecvCategory, core::Name Name, core::SourceRange Span, ExtendLookupKind Kind, hir::DefId* HiddenPrivateOut, CandidateHosts* HostInstancesOut, CheckedExprResult::OverloadSet* NonMethodsOut = nullptr);
            std::vector<CheckedExprResult::OverloadSet> lookupExtendMethodLayers(hir::TypeId StaticType, hir::PlaceCategory RecvCategory, core::Name Name, core::SourceRange Span, bool Static, hir::DefId* HiddenPrivateOut = nullptr, CandidateHosts* HostInstancesOut = nullptr);
            std::optional<DirectCallPlan> resolveInstanceMethodCall(std::string_view Name, const CheckedExprResult& Receiver, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, ScopeId CallScope, core::SourceRange Span, bool Diagnose, const OverloadResolver::ArgumentProbe& Probe = {}, bool* OutHasAnyCandidates = nullptr, std::vector<hir::DefId>* OutAllCandidates = nullptr, bool DiagnoseWhenEmpty = true);
            CheckedExprResult checkUnaryProtocol(frontend::ast::UnaryOpKind Op, const CheckedExprResult& Operand, ScopeId CurrentScope, core::SourceRange Span);
            std::optional<DirectCallPlan> resolveBinaryProtocol(std::string_view Name, const CheckedExprResult& Left, const CheckedExprResult& Right, const frontend::ast::Argument& Argument, ScopeId CurrentScope, core::SourceRange Span, bool Diagnose, const OverloadResolver::ArgumentProbe& Probe = {}, bool Contains = false);
            CheckedExprResult checkBinaryProtocol(const frontend::ast::BinaryExpr& Expr, CheckedExprResult Left, CheckedExprResult Right, std::optional<ScopeId> ArgumentScope = std::nullopt);
            CheckedExprResult lowerSequenceOperation(const frontend::ast::BinaryExpr& Expr, CheckedExprResult Left, CheckedExprResult Right);
            const hir::HirStmt* checkCompoundOperator(const frontend::ast::AssignStmt& Stmt, ScopeId Scope, CheckedExprResult Target, hir::CleanupScopeId SavedScope = {}, std::vector<const hir::HirStmt*>* SavedOperands = nullptr);
            const hir::HirStmt* checkIndexCompound(const frontend::ast::AssignStmt& Stmt, const frontend::ast::SubscriptOrGenericExpr& Index, ScopeId Scope, CheckedExprResult Base, std::span<frontend::ast::Argument> Raw, std::span<CheckedExprResult> Values);
            bool saveProtocolArgument(CheckedExprResult& Value, ArgumentPlan& Plan, core::SourceRange Span, hir::CleanupScopeId Scope, std::vector<const hir::HirStmt*>& Prefix);
            hir::LocalSlotId saveOperand(CheckedExprResult& Operand, hir::CleanupScopeId Scope, std::vector<const hir::HirStmt*>& Prefix, bool PreservePlace, bool Mutable = false, bool RetainDirectBorrow = false);
            CheckedExprResult buildProtocolCall(const DirectCallPlan& Plan, const CheckedExprResult& Base, std::span<const frontend::ast::Argument> Raw, std::span<const CheckedExprResult> Values, core::SourceRange Span, bool Setter);
            const hir::HirStmt* checkIndexWrite(const frontend::ast::AssignStmt& Stmt, const frontend::ast::SubscriptOrGenericExpr& Index, ScopeId Scope, CheckedExprResult Base);
            std::optional<DirectCallPlan> resolveIndexGetter(const frontend::ast::SubscriptOrGenericExpr& Index, ScopeId Scope, const CheckedExprResult& Base, std::span<CheckedExprResult> Keys, core::SourceRange Span, bool* OutHasAnyCandidates = nullptr);
            bool selectIndexWrite(core::SourceRange Span, ScopeId Scope, const CheckedExprResult& Base, std::span<const frontend::ast::Argument> Raw, std::span<const CheckedExprResult> Values, std::optional<DirectCallPlan>& Getter, std::optional<DirectCallPlan>& Setter, ConversionPlan& Update);
            bool checkSliceLifetime(const hir::HirExpr* Expr, bool Returning);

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
            ComptimeEvaluator* Evaluator = nullptr;
            LocalFunctionHandler HandleLocalFunction;
            LocalDeclHandler HandleLocalDecl;
            TemplateInstantiator* Instantiator = nullptr;
            std::function<void(hir::DefId, const hir::MonomorphKey*, core::SourceId, core::SourceRange)> EnqueueInstantiation;
            UntypedNumericEvaluator NumEval;
            ConversionChecker Conv;
            OverloadResolver Overloads;
            SwitchChecker Switches;
            std::vector<std::pair<hir::DefId, std::size_t>> CheckingDefaults;
            MemberBindingObserver* MemberObserver = nullptr;
            ActiveFuncState* Active = nullptr;
    };
} // namespace ink::sema

#endif
