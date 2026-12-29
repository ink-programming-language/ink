#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/decl_query.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/resolve/qualified_path_util.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"
#include "ink/sema/types/coroutine_handle.h"

#include <algorithm>
#include <deque>
#include <optional>
#include <variant>
#include <string>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    namespace
    {
        namespace ast = frontend::ast;

        std::optional<hir::GenericArg> lookupBoundTemplateArg(const SemaSession& Session, ScopeId Scope, core::Name Name) noexcept
        {
            for (ScopeId Cursor = Scope; Cursor.valid(); Cursor = Session.nameResolver().scope(Cursor).Parent)
            {
                const auto& Bound = Session.nameResolver().scope(Cursor).BoundTemplateArgs;
                if (const auto It = Bound.find(Name); It != Bound.end())
                {
                    return It->second;
                }
            }
            return std::nullopt;
        }

        const Phase1Binding* lookupPhase1TypeBinding(const SemaSession& Session, ScopeId Scope, const void* NodePtr, core::SourceRange Span) noexcept
        {
            for (ScopeId Cursor = Scope; Cursor.valid(); Cursor = Session.nameResolver().scope(Cursor).Parent)
            {
                const auto& Node = Session.nameResolver().scope(Cursor);
                if (Node.ActiveSkeleton != nullptr && Node.ActiveSyntaxRoot.has_value())
                {
                    return Node.ActiveSkeleton->Phase1Bindings.findByNodeOrSpan(*Node.ActiveSyntaxRoot, NodePtr, Span);
                }
            }
            return nullptr;
        }

        core::SourceId sourceForScope(SemaSession& Session, ScopeId Scope)
        {
            const auto* Module = Session.getSourceModule(Session.nameResolver().scope(Scope).OwnerModule);
            return Module != nullptr ? Module->sourceId() : core::SourceId{};
        }

        // Alias targets and generic arguments are parsed as expressions. Preserve the
        // entire path so they follow the same rules as an explicit type annotation.
    } // namespace

    const ast::NamedType* namedTypeFromExpr(ast::ASTContext& Context, const ast::Expr* Expr)
    {
        std::vector<ast::TypeSegment> Segments;
        const ast::Expr* Cursor = Expr;
        while (Cursor != nullptr)
        {
            const auto End = Cursor->getSourceRange().getEnd();
            std::vector<ast::TypeSegmentSuffix> Suffixes;
            while (const auto* Args = ast::dynCast<ast::SubscriptOrGenericExpr>(Cursor))
            {
                INK_RETURN_IF(Args->IsOptional || Args->Target == nullptr, nullptr);
                Suffixes.push_back({Args->Args, {Args->Target->getSourceRange().getEnd(), Args->getSourceRange().getEnd()}});
                Cursor = Args->Target;
            }
            std::reverse(Suffixes.begin(), Suffixes.end());
            if (const auto* Member = ast::dynCast<ast::MemberAccessExpr>(Cursor))
            {
                INK_RETURN_IF(Member->AccessKind != ast::MemberAccessKind::Dot, nullptr);
                Segments.push_back({Member->Member, Context.copySpan(Suffixes), {Member->Member.Span.getBegin(), End}});
                Cursor = Member->Base;
                continue;
            }
            if (const auto* Id = ast::dynCast<ast::IdentifierExpr>(Cursor))
            {
                const auto Name = ast::DeclName::makeIdentifier(Id->Name, Id->getSourceRange());
                Segments.push_back({Name, Context.copySpan(Suffixes), {Name.Span.getBegin(), End}});
                std::reverse(Segments.begin(), Segments.end());
                return Context.make<ast::NamedType>(Context.copySpan(Segments), Expr->getSourceRange());
            }
            if (const auto* Dyn = ast::dynCast<ast::DynamicIdentExpr>(Cursor))
            {
                const auto Name = ast::DeclName::makeDynamicIdent(Dyn, Dyn->getSourceRange());
                Segments.push_back({Name, Context.copySpan(Suffixes), {Name.Span.getBegin(), End}});
                std::reverse(Segments.begin(), Segments.end());
                return Context.make<ast::NamedType>(Context.copySpan(Segments), Expr->getSourceRange());
            }
            if (const auto* Splice = ast::dynCast<ast::SpliceExpr>(Cursor))
            {
                Segments.push_back({Splice, Context.copySpan(Suffixes), {Splice->getSourceRange().getBegin(), End}});
                std::reverse(Segments.begin(), Segments.end());
                return Context.make<ast::NamedType>(Context.copySpan(Segments), Expr->getSourceRange());
            }
            return nullptr;
        }
        return nullptr;
    }

    const ast::TypeNode* typeSyntaxFromExpr(ast::ASTContext& Context, const ast::Expr* Expr)
    {
        while (const auto* Paren = ast::dynCast<ast::ParenExpr>(Expr))
        {
            Expr = Paren->Inner;
        }
        if (const auto* Func = ast::dynCast<ast::FuncTypeExpr>(Expr))
        {
            return Func->Type;
        }
        if (const auto* Unary = ast::dynCast<ast::UnaryExpr>(Expr))
        {
            const auto* Inner = typeSyntaxFromExpr(Context, Unary->Operand);
            INK_RETURN_IF(Inner == nullptr, nullptr);
            switch (Unary->Op)
            {
            case ast::UnaryOpKind::Deref:
            case ast::UnaryOpKind::ConstPointer:
                return Context.make<ast::PointerType>(Inner, Unary->Op == ast::UnaryOpKind::ConstPointer, Unary->OpSpan, Unary->getSourceRange());
            case ast::UnaryOpKind::AddressOf:
            case ast::UnaryOpKind::ConstReference:
                return Context.make<ast::ReferenceType>(Inner, Unary->Op == ast::UnaryOpKind::ConstReference, Unary->OpSpan, Unary->getSourceRange());
            default:
                return nullptr;
            }
        }
        return namedTypeFromExpr(Context, Expr);
    }

    namespace
    {
        std::string_view typePositionContextName(TypePositionKind Position) noexcept
        {
            switch (Position)
            {
            case TypePositionKind::GeneralTypeExpr:
                return "type expression";
            case TypePositionKind::TopLevelOrStaticVar:
                return "top-level or static variable";
            case TypePositionKind::LocalVar:
                return "mutable local variable";
            case TypePositionKind::LocalConst:
                return "local constant binding";
            case TypePositionKind::ForInBinding:
                return "for-in loop binding";
            case TypePositionKind::StructOrClassVarField:
                return "mutable field";
            case TypePositionKind::StructOrClassConstField:
                return "const field";
            case TypePositionKind::UnionField:
                return "union field";
            case TypePositionKind::ValueParam:
                return "function parameter";
            case TypePositionKind::ForwardParam:
                return "forward parameter";
            case TypePositionKind::ReturnType:
                return "return type";
            case TypePositionKind::PointerPointee:
                return "pointer target";
            case TypePositionKind::ReferenceReferent:
                return "reference target";
            case TypePositionKind::ArrayOrSliceElement:
                return "array or slice element";
            case TypePositionKind::TupleElement:
                return "tuple element";
            case TypePositionKind::NewTarget:
                return "'new' target";
            case TypePositionKind::CastTarget:
                return "cast target";
            case TypePositionKind::BaseClauseItem:
                return "base clause";
            case TypePositionKind::ExtendTarget:
                return "'extend' target";
            }
            return "type position";
        }
    } // namespace

    // Task and generator handles have a fixed two-pointer representation.
    // Rebind the field owner and method key even when the instance is first
    // needed by a synthesized call instead of an explicit type expression.
    hir::TypeId instantiateCoroutineHandle(SemaSession& Session, hir::DefId Template, hir::TypeId Item)
    {
        auto& Types = Session.typeTable();
        const auto Argument = hir::GenericArg::makeType(Item);
        const auto* Key = Session.internMonomorphKey({.TemplateDef = Template, .CanonicalArgs = {&Argument, 1U}});
        const auto Generic = Types.findNominal(Template);
        const auto Result = Types.internNominalInstance(Template, *Key, hir::TypeFlags::None);
        if (Generic && !Session.layoutTable().findNominalInfo(Result))
        {
            if (const auto* Shape = Session.layoutTable().findNominalInfo(*Generic))
            {
                auto Info = *Shape;
                std::vector<hir::FieldMeta> Fields(Info.Fields.begin(), Info.Fields.end());
                for (auto& Field : Fields)
                {
                    Field.OwnerType = Result;
                }
                Info.Fields = Fields;
                if (Info.LayerDeinit.valid())
                {
                    Info.LayerDeinit.InstanceKey = Types.get(Result).InstanceKey;
                }
                if (Info.MoveAssign.valid())
                {
                    Info.MoveAssign.InstanceKey = Types.get(Result).InstanceKey;
                }
                Session.storeNominalInfo(Result, Info);
            }
        }
        if (Session.findExpandedContainer(Template, Key) == nullptr)
        {
            const auto BaseContRes = Session.getExpandedContainer(Template, nullptr);
            if (BaseContRes && *BaseContRes != nullptr)
            {
                const auto* BaseCont = *BaseContRes;
                ExpandedContainer Copy;
                Copy.ContainerDef = Template;
                Copy.InstanceKey = Key;
                Copy.Kind = BaseCont->Kind;
                Copy.ContainerScope = BaseCont->ContainerScope;
                Copy.OrderedDecls = BaseCont->OrderedDecls;
                Copy.DeclarationPositions = BaseCont->DeclarationPositions;
                Copy.ExpansionCompleted = true;
                Session.storeExpandedContainer(Template, Key, std::move(Copy));
            }
        }
        return Result;
    }

    const ExpandedContainer* TypeResolver::matchExtension(hir::DefId Def, hir::TypeId Type, ModuleId Module, core::SourceId Source, core::SourceRange Span) const
    {
        const auto* Valid = Session.findValidatedExtend(Def);
        INK_RETURN_IF(!Valid || (!Valid->IsGenericExtend && Valid->ConcreteTargetType != Type), nullptr);
        auto& Engine = Session.queryEngine();
        Engine.recordDependency(QueryKey::makeDecl(QueryKind::ExtendValidate, Def), Source, Span);
        const auto* Members = Valid->IsGenericExtend ? (Services.MatchGenericExtend ? Services.MatchGenericExtend(Def, *Valid, Type, Module, Source, Span) : nullptr) : Session.findExpandedContainer(Def, nullptr);
        if (Members)
        {
            Engine.recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, Def, Members->InstanceKey), Source, Span);
        }
        return Members;
    }

    TypeResolver::TypeResolver(SemaSession& Session, const SemaServices& Services, FfiValidator& Ffi, LayoutCalculator& Layouts)
        : Session(Session),
          Services(Services),
          Ffi(Ffi),
          Layouts(Layouts)
    {
    }

    std::string TypeResolver::formatTypeName(hir::TypeId Type) const
    {
        return sema::formatTypeName(Session, Type);
    }

    bool TypeResolver::validateTypeForPosition(hir::TypeId Type, TypePositionKind Position, bool InsideComptimeContext, core::SourceId Source, core::SourceRange Span) const
    {
        INK_RETURN_IF(!Type.valid() || Type == Session.typeTable().builtinError(), false);

        const hir::SemType& Info = Session.typeTable().get(Type);
        const std::string ContextName(typePositionContextName(Position));

        if (Info.Kind == hir::SemTypeKind::Void)
        {
            if (Position != TypePositionKind::ReturnType && Position != TypePositionKind::GeneralTypeExpr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidVoidTypePosition>(Source, Span, ContextName);
                return false;
            }
        }

        if (Info.Kind == hir::SemTypeKind::Reference)
        {
            const bool Allowed = Position == TypePositionKind::GeneralTypeExpr || Position == TypePositionKind::LocalConst || Position == TypePositionKind::ForInBinding || Position == TypePositionKind::StructOrClassConstField || Position == TypePositionKind::ValueParam || Position == TypePositionKind::ReturnType || Position == TypePositionKind::TupleElement;
            if (!Allowed)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidReferenceTypePosition>(Source, Span, formatTypeName(Type), ContextName);
                return false;
            }
        }

        if (hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsInterface))
        {
            // Forward parameters bind interface views. Type arguments are checked at their instantiated use sites.
            const bool Allowed = Position == TypePositionKind::GeneralTypeExpr || Position == TypePositionKind::PointerPointee || Position == TypePositionKind::ReferenceReferent || Position == TypePositionKind::ForwardParam || Position == TypePositionKind::BaseClauseItem || Position == TypePositionKind::ExtendTarget;
            if (!Allowed)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBareInterfaceByValue>(Source, Span, formatTypeName(Type), ContextName);
                return false;
            }
        }

        if (hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsOpaqueFfi))
        {
            const bool Allowed = Position == TypePositionKind::GeneralTypeExpr || Position == TypePositionKind::PointerPointee || Position == TypePositionKind::ExtendTarget;
            if (!Allowed)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaOpaqueTypeByValue>(Source, Span, formatTypeName(Type), ContextName);
                return false;
            }
        }

        if (!InsideComptimeContext && hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsComptimeOnly))
        {
            const bool Allowed = Position == TypePositionKind::GeneralTypeExpr;
            if (!Allowed)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeOnlyTypeInRuntime>(Source, Span, formatTypeName(Type), ContextName);
                return false;
            }
        }

        return true;
    }

    // Type arguments and aliases share the same explicit continuation stack.
    // In particular, qualified aliases take the very same path as local ones.
    namespace
    {
        struct CompoundTarget
        {
                std::optional<BuiltinTypeConstructor> Constructor;
                std::span<const ast::GenericArg> Arguments;
                std::vector<hir::TypeId> Elements;
                hir::DefId HandleTemplate;
        };

        using NamedTarget = std::variant<hir::TypeId, hir::DefId, CompoundTarget>;

        NamedTarget lookupNamedType(TypeResolver& Resolver, SemaSession& Session, const ast::NamedType& Node, ScopeId Scope, HygieneId RefHygiene);
    } // namespace

    // Node continuations and query transactions share a LIFO stack. Deque growth
    // preserves guard addresses, including when another alias occurs inside a
    // function parameter, return type, pointer, reference or slice.
    struct TypeResolver::Resolution
    {
            // A selected arm is type syntax, not necessarily a value expression
            // (for example tuple[]). Resolve it in the current pack element scope.
            const ast::TypeNode* selectedTypeSyntax(const ast::Expr* Expr, ScopeId Scope, core::SourceId Source)
            {
                const auto Evaluate = [&](const ast::Expr* Condition) -> std::optional<bool>
                {
                    const auto Value = Resolver.Services.evaluateConstant(Condition, Session.typeTable().builtinBool(), Scope, Source);
                    INK_RETURN_IF(!Value, std::nullopt);
                    const auto& Constant = Session.constValPool().get(*Value);
                    INK_RETURN_IF(Constant.Kind != ComptimeValueKind::Bool, std::nullopt);
                    return Constant.boolValue();
                };
                while (Expr)
                {
                    if (const auto* Paren = ast::dynCast<ast::ParenExpr>(Expr))
                    {
                        Expr = Paren->Inner;
                        continue;
                    }
                    const auto* Conditional = ast::dynCast<ast::IfExpr>(Expr);
                    if (!Conditional || !Conditional->IsComptime)
                    {
                        return typeSyntaxFromExpr(Session.syntheticAstContext(), Expr);
                    }
                    const auto First = Evaluate(Conditional->Condition);
                    INK_RETURN_IF(!First, nullptr);
                    if (*First)
                    {
                        Expr = Conditional->ThenExpr;
                        continue;
                    }
                    Expr = Conditional->ElseExpr;
                    for (const auto& Arm : Conditional->ElifBranches)
                    {
                        const auto Selected = Evaluate(Arm.Condition);
                        INK_RETURN_IF(!Selected, nullptr);
                        if (*Selected)
                        {
                            Expr = Arm.ThenExpr;
                            break;
                        }
                    }
                }
                return nullptr;
            }

            struct Request
            {
                    const ast::TypeNode* Node;
                    ScopeId Scope;
                    HygieneId Hygiene;
                    TypePositionKind Position;
                    const hir::MonomorphKey* Subst;
                    bool Comptime;

                    Request child(const ast::TypeNode* Inner, TypePositionKind ChildPosition) const
                    {
                        return {Inner, Scope, Hygiene, ChildPosition, Subst, Comptime};
                    }
            };

            struct AliasFrame
            {
                    AliasFrame(SemaSession& Session, hir::DefId Def, const hir::MonomorphKey* Instance, core::SourceId Source, core::SourceRange Span)
                        : Def(Def),
                          Instance(Instance),
                          Guard(Session.queryEngine(), QueryKey::makeDecl(QueryKind::TypeAliasExpand, Def, Instance), Source, Span)
                    {
                    }

                    hir::DefId Def;
                    const hir::MonomorphKey* Instance;
                    QueryGuard Guard;
                    std::optional<LintSnapshotGuard> Lint;
                    SemTypeAliasDetail Detail;
            };

            struct FunctionState
            {
                    FunctionState(LintScopeStack& Stack, std::uint64_t Mask, hir::AbiKind Abi)
                        : Allow(Stack, Mask),
                          Abi(Abi)
                    {
                    }

                    AllowScopeGuard Allow;
                    hir::AbiKind Abi;
                    std::vector<hir::SemFuncParam> Params;
            };

            struct NodeFrame
            {
                    NodeFrame(Request Input, core::SourceId Source)
                        : Input(Input),
                          Source(Source)
                    {
                    }

                    Request Input;
                    core::SourceId Source;
                    std::optional<CompoundTarget> Compound;
                    std::optional<FunctionState> Function;
            };

            explicit Resolution(TypeResolver& Resolver)
                : Resolver(Resolver),
                  Session(Resolver.Session),
                  Error(Session.typeTable().builtinError()),
                  Result(Error)
            {
            }

            hir::TypeId run()
            {
                while (Next || !Frames.empty())
                {
                    if (Session.options().Cancel.isCancelled())
                    {
                        // Unwind query and lint guards in lockstep. The engine
                        // rolls back pending versions when it observes cancellation.
                        while (!Frames.empty())
                        {
                            Frames.pop_back();
                        }
                        return Error;
                    }
                    if (Next)
                    {
                        const Request Input = *Next;
                        Next.reset();
                        Result = Error;
                        if (Input.Node != nullptr)
                        {
                            beginNode(Input);
                        }
                        continue;
                    }
                    if (auto* Alias = std::get_if<AliasFrame>(&Frames.back()))
                    {
                        if (Result != Error)
                        {
                            Alias->Detail.ResolvedTargetType = Result;
                            Session.storeTypeAliasDetail(Alias->Def, Alias->Detail, Alias->Instance);
                        }
                        if (Alias->Guard.finish(Result != Error ? QueryOutcome::Success : QueryOutcome::Failure) != QueryStatus::Completed)
                        {
                            Result = Error;
                        }
                    }
                    else if (Result != Error)
                    {
                        finishNode(std::get<NodeFrame>(Frames.back()));
                        if (Next)
                        {
                            continue;
                        }
                    }
                    Frames.pop_back();
                }
                return Result;
            }

            void beginAlias(hir::DefId Def, const hir::MonomorphKey* Instance, core::SourceId Source, core::SourceRange Span)
            {
                auto& Frame = std::get<AliasFrame>(Frames.emplace_back(std::in_place_type<AliasFrame>, Session, Def, Instance, Source, Span));
                if (Frame.Guard.enterResult() != QueryEnterResult::Entered)
                {
                    if (Frame.Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
                    {
                        if (const auto Detail = Session.unwrapModuleLoad(Session.getTypeAliasDetail(Def, Instance)); Detail && *Detail != nullptr && (*Detail)->ResolvedTargetType.valid())
                        {
                            Result = (*Detail)->ResolvedTargetType;
                        }
                    }
                    Frames.pop_back();
                    return;
                }

                const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def);
                INK_RETURN_IF(Header == nullptr || Header->AstDecl == nullptr || Header->AstDecl->getKind() != ast::DeclKind::TypeAlias);
                Frame.Lint.emplace(Session.lintScopes(), Header->InheritedAllowLintMask);
                Frame.Detail.TargetExprSyntax = ast::cast<ast::TypeAliasDecl>(Header->AstDecl)->AliasedExpr;
                ScopeId AliasScope = Header->LexicalScope;
                if (Instance != nullptr && Header->OwnerDef.valid())
                {
                    if (const auto* OwnerCont = Session.findExpandedContainer(Header->OwnerDef, Instance))
                    {
                        AliasScope = OwnerCont->ContainerScope;
                    }
                }
                Frame.Detail.DefinitionScope = AliasScope;
                const auto* Target = selectedTypeSyntax(Frame.Detail.TargetExprSyntax, AliasScope, Header->Origin.Source);
                if (Target == nullptr)
                {
                    // A failed lookup may already have a cached diagnostic.
                    // Only a non-type target needs an alias-specific error here.
                    const std::string Name(core::NamePool::instance().text(Header->Name));
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeAliasNotAType>(Header->Origin.Source, Header->Origin.Span, Name, "<non-type>");
                    return;
                }
                Next = Request{Target, AliasScope, Header->Hygiene, TypePositionKind::GeneralTypeExpr, Instance, Header->IsComptime};
            }

            void beginNode(Request Input)
            {
                const auto Source = sourceForScope(Session, Input.Scope);
                auto& Frame = std::get<NodeFrame>(Frames.emplace_back(std::in_place_type<NodeFrame>, Input, Source));
                const auto* Node = Input.Node;
                switch (Node->getKind())
                {
                case ast::TypeKind::Error:
                    break;
                case ast::TypeKind::Pointer:
                    Next = Input.child(ast::cast<ast::PointerType>(Node)->Inner, TypePositionKind::PointerPointee);
                    break;
                case ast::TypeKind::Reference:
                    Next = Input.child(ast::cast<ast::ReferenceType>(Node)->Inner, TypePositionKind::ReferenceReferent);
                    break;
                case ast::TypeKind::Named:
                    {
                        const auto Target = lookupNamedType(Resolver, Session, *ast::cast<ast::NamedType>(Node), Input.Scope, Input.Hygiene);
                        if (const auto* Type = std::get_if<hir::TypeId>(&Target))
                        {
                            Result = *Type;
                        }
                        else if (const auto* Alias = std::get_if<hir::DefId>(&Target))
                        {
                            beginAlias(*Alias, nullptr, Source, Node->getSourceRange());
                        }
                        else
                        {
                            Frame.Compound = std::get<CompoundTarget>(Target);
                            if (Frame.Compound->Constructor == BuiltinTypeConstructor::Code)
                            {
                                const auto CodeKindDef = Session.wellKnownItems().tryGet(WellKnownItemKind::CodeKindEnum);
                                if (!CodeKindDef)
                                {
                                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Node->getSourceRange(), "CodeKind");
                                    Result = Error;
                                }
                                else
                                {
                                    const hir::TypeId CodeKindTy = Session.typeTable().internNominal(*CodeKindDef, hir::TypeFlags::None);
                                    const auto Val = Resolver.Services.evaluateConstant(Frame.Compound->Arguments.front().Value, CodeKindTy, Input.Scope, Source);
                                    const auto Disc = Val ? Session.constValPool().get(*Val).intValue().tryGetUInt64() : std::nullopt;
                                    if (Disc && *Disc < ast::CodeSlotKindCount)
                                    {
                                        Result = Session.typeTable().builtinCodeFragment(static_cast<ast::CodeSlotKind>(*Disc));
                                    }
                                    else
                                    {
                                        if (Val)
                                        {
                                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Frame.Compound->Arguments.front().Span, "invalid CodeKind value");
                                        }
                                        Result = Error;
                                    }
                                }
                                Frame.Compound.reset();
                            }
                            else if (Frame.Compound->Arguments.empty())
                            {
                                Result = Session.typeTable().internTuple({});
                                Frame.Compound.reset();
                            }
                            else
                            {
                                requestElement(Frame);
                            }
                        }
                        break;
                    }
                case ast::TypeKind::Func:
                    beginFunction(Frame, *ast::cast<ast::FuncType>(Node));
                    break;
                case ast::TypeKind::Paren:
                    {
                        const auto& Paren = *ast::cast<ast::ParenType>(Node);
                        const auto* Inner = selectedTypeSyntax(Paren.Inner, Input.Scope, Source);
                        hir::TypeId BaseTy;
                        if (Inner && Paren.Suffixes.empty() && Paren.TailSegments.empty())
                        {
                            Next = Input.child(Inner, TypePositionKind::GeneralTypeExpr);
                            break;
                        }
                        if (Inner)
                        {
                            BaseTy = Resolver.resolveTypeNode(Inner, Input.Scope, Input.Hygiene, TypePositionKind::GeneralTypeExpr, Input.Subst, true);
                        }
                        else
                        {
                            const auto Value = Resolver.Services.evaluateConstant(Paren.Inner, Session.typeTable().builtinMetaType(), Input.Scope, Source);
                            if (Value)
                            {
                                BaseTy = Session.constValPool().get(*Value).metaTypeValue();
                            }
                        }
                        if (!BaseTy.valid() || BaseTy == Error)
                        {
                            if (!Inner && !ast::dynCast<ast::CallExpr>(Paren.Inner))
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidTypeofOperand>(Source, Node->getSourceRange(), "expected a type expression");
                            }
                            Result = Error;
                            break;
                        }
                        if (Paren.TailSegments.empty())
                        {
                            Result = BaseTy;
                            break;
                        }
                        // Resolve trailing member type segments (e.g. `(typeof(x)).Inner`).
                        hir::TypeId CurTy = BaseTy;
                        bool TailOk = true;
                        for (const auto& Seg : Paren.TailSegments)
                        {
                            if (Seg.name() == nullptr || !Seg.name()->isIdentifier())
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Seg.Span, "dynamic name in type path");
                                TailOk = false;
                                break;
                            }
                            const core::Name SegName = Seg.name()->identifier();
                            hir::DefId MemberDef;
                            bool Advanced = false;
                            for (hir::TypeId Walk = CurTy; Walk.valid() && !MemberDef.valid();)
                            {
                                const auto& WalkVal = Session.typeTable().get(Walk);
                                const ExpandedContainer* Members = WalkVal.NominalDef.valid() ? Session.findExpandedContainer(WalkVal.NominalDef, WalkVal.InstanceKey) : nullptr;
                                if (Members != nullptr)
                                {
                                    const auto& Syms = Session.nameResolver().scope(Members->ContainerScope).Symbols;
                                    if (const auto It = Syms.find(SegName); It != Syms.end() && !It->second.empty())
                                    {
                                        MemberDef = It->second.front().Def;
                                        if (const auto* MHdr = Session.findLoadedDeclHeader(MemberDef); MHdr && MHdr->Kind == SemDeclKind::TypeAlias && !MHdr->IsTemplate && WalkVal.InstanceKey != nullptr)
                                        {
                                            CurTy = Resolver.resolveTypeAlias(MemberDef, WalkVal.InstanceKey, Source, Seg.Span);
                                            Advanced = true;
                                        }
                                        break;
                                    }
                                }
                                const auto* WalkInfo = Session.layoutTable().findNominalInfo(Walk);
                                Walk = WalkInfo ? WalkInfo->DirectBaseType : hir::TypeId{};
                            }
                            if (Advanced)
                            {
                                if (CurTy == Error)
                                {
                                    TailOk = false;
                                    break;
                                }
                                continue;
                            }
                            const SemDeclHeader* MHdr = MemberDef.valid() ? Session.findLoadedDeclHeader(MemberDef) : nullptr;
                            if (!MHdr)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Seg.Span, core::NamePool::instance().text(SegName));
                                TailOk = false;
                                break;
                            }
                            if (MHdr->IsTemplate && Seg.Suffixes.size() == 1U && Seg.Suffixes[0].genericArgs() != nullptr && Resolver.services().InstantiateGenericType)
                            {
                                CurTy = Resolver.services().InstantiateGenericType(MemberDef, *Seg.Suffixes[0].genericArgs(), Input.Scope, Source, Seg.Span, Session.diagEmitter().inSfinaeTrap());
                            }
                            else if (MHdr->Kind == SemDeclKind::TypeAlias)
                            {
                                CurTy = Resolver.resolveTypeAlias(MemberDef, nullptr, Source, Seg.Span);
                            }
                            else if (MHdr->Kind == SemDeclKind::Struct || MHdr->Kind == SemDeclKind::Class || MHdr->Kind == SemDeclKind::Union || MHdr->Kind == SemDeclKind::Enum || MHdr->Kind == SemDeclKind::Interface)
                            {
                                hir::TypeFlags F = MHdr->IsOpaqueFfi ? hir::TypeFlags::IsOpaqueFfi : hir::TypeFlags::None;
                                if (MHdr->Kind == SemDeclKind::Interface)
                                {
                                    F |= hir::TypeFlags::IsInterface;
                                }
                                else if (MHdr->Kind == SemDeclKind::Class)
                                {
                                    F |= hir::TypeFlags::IsClass;
                                }
                                CurTy = Session.typeTable().internNominal(MemberDef, F);
                            }
                            else
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Seg.Span, core::NamePool::instance().text(SegName));
                                TailOk = false;
                                break;
                            }
                            if (!CurTy.valid() || CurTy == Error)
                            {
                                TailOk = false;
                                break;
                            }
                        }
                        Result = TailOk ? CurTy : Error;
                    }
                    break;
                }
            }

            void requestElement(NodeFrame& Frame)
            {
                auto& Target = *Frame.Compound;
                // Expand any pack-expanded tuple elements (e.g. tuple[A, Ts..., B]) inline using SemaServices pack callbacks.
                if (Target.Constructor == BuiltinTypeConstructor::Tuple)
                {
                    while (Target.Elements.size() < Target.Arguments.size() && Target.Arguments[Target.Elements.size()].IsPackExpansion)
                    {
                        const auto& PackArg = Target.Arguments[Target.Elements.size()];
                        const ModuleId OwnerMod = Session.nameResolver().scope(Frame.Input.Scope).OwnerModule;
                        std::vector<hir::TypeId> Expanded;
                        const auto AppendSpliceTypeSequence = [&](const ast::SpliceExpr* Splice, core::SourceRange Spn, std::vector<hir::TypeId>& Dest) -> bool
                        {
                            std::optional<ComptimeValue> Val;
                            if (Splice->Substitution.isBound())
                            {
                                if (const CodeSubstitutionSlot* Slot = Session.findCodeSubstitution(Splice->Substitution, false); Slot != nullptr && Slot->CapturedPayload.valid())
                                {
                                    Val = Session.constValPool().get(Slot->CapturedPayload);
                                }
                            }
                            else if (Splice->Inner != nullptr)
                            {
                                if (const auto ValId = Resolver.Services.evaluateConstant(Splice->Inner, hir::TypeId{}, Frame.Input.Scope, Frame.Source))
                                {
                                    Val = Session.constValPool().get(*ValId);
                                }
                            }
                            INK_RETURN_IF(!Val.has_value(), false);
                            const auto& SeqTy = Session.typeTable().get(Val->Type);
                            if ((SeqTy.Kind != hir::SemTypeKind::Array && SeqTy.Kind != hir::SemTypeKind::Slice && SeqTy.Kind != hir::SemTypeKind::Tuple) || Val->Kind != ComptimeValueKind::Aggregate)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Frame.Source, Spn, "sequence of Type or type", sema::formatTypeName(Session, Val->Type));
                                return false;
                            }
                            const HygieneId SiteHyg = Frame.Input.Hygiene.valid() ? Frame.Input.Hygiene : Session.hygieneTable().rootHygieneForModule(OwnerMod);
                            for (const ComptimeValue& Elem : Val->Elements)
                            {
                                if (Elem.Kind == ComptimeValueKind::MetaType)
                                {
                                    Dest.push_back(Elem.metaTypeValue());
                                }
                                else if (Elem.Kind == ComptimeValueKind::CodeFragment)
                                {
                                    INK_RETURN_IF(!Resolver.Services.SpliceCodeFragment, false);
                                    auto One = Resolver.Services.SpliceCodeFragment(CodeFragmentId{Elem.BlobOrFragmentId}, ast::CodeSlotKind::Type, SiteHyg, OwnerMod, Splice->DollarTokenOrdinal, Frame.Source, Spn);
                                    if (!One)
                                    {
                                        Session.diagEmitter().emitErrorDiagnostic(std::move(One.error()));
                                        return false;
                                    }
                                    const hir::TypeId ETy = Resolver.resolveTypeNode(One->Slot.Type, Frame.Input.Scope, One->AppliedHygiene, TypePositionKind::TupleElement, Frame.Input.Subst, Frame.Input.Comptime);
                                    INK_RETURN_IF(!ETy.valid() || ETy == Error, false);
                                    Dest.push_back(ETy);
                                }
                                else
                                {
                                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Frame.Source, Spn, "Type", sema::formatTypeName(Session, Elem.Type));
                                    return false;
                                }
                            }
                            return true;
                        };

                        if (const auto* Splice = ast::dynCast<ast::SpliceExpr>(PackArg.Value))
                        {
                            if (!AppendSpliceTypeSequence(Splice, PackArg.Span, Expanded))
                            {
                                Result = Error;
                                return;
                            }
                        }
                        else
                        {
                            std::vector<core::Name> PackNames;
                            std::size_t Len = 0U;
                            if (!Resolver.Services.CollectExprPacks || !Resolver.Services.CollectExprPacks(PackArg.Value, Frame.Input.Scope, PackNames, Len, Frame.Source, PackArg.Span))
                            {
                                Result = Error;
                                return;
                            }
                            for (std::size_t E = 0U; E < Len; ++E)
                            {
                                const ScopeId ElemScope = Session.nameResolver().createScope(Frame.Input.Scope, OwnerMod, ScopeKind::TemplateParams);
                                Session.nameResolver().scope(ElemScope).ActiveSkeleton = Session.nameResolver().scope(Frame.Input.Scope).ActiveSkeleton;
                                Session.nameResolver().scope(ElemScope).ActiveSyntaxRoot = Session.nameResolver().scope(Frame.Input.Scope).ActiveSyntaxRoot;
                                for (const core::Name PName : PackNames)
                                {
                                    if (const auto Bound = lookupBoundTemplateArg(Session, Frame.Input.Scope, PName); Bound && Bound->isPack())
                                    {
                                        Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = Bound->packElements()[E];
                                    }
                                }
                                const hir::TypeId ElemTy = Resolver.resolveTypeExpr(PackArg.Value, ElemScope, Frame.Input.Hygiene, TypePositionKind::TupleElement, Frame.Input.Subst, Frame.Input.Comptime);
                                if (!ElemTy.valid() || ElemTy == Error)
                                {
                                    Result = Error;
                                    return;
                                }
                                Expanded.push_back(ElemTy);
                            }
                        }
                        std::vector<hir::TypeId> AllElems = Target.Elements;
                        AllElems.insert(AllElems.end(), Expanded.begin(), Expanded.end());
                        for (std::size_t Rem = Target.Elements.size() + 1U; Rem < Target.Arguments.size(); ++Rem)
                        {
                            const auto& NextArg = Target.Arguments[Rem];
                            if (NextArg.IsPackExpansion)
                            {
                                if (const auto* RemSplice = ast::dynCast<ast::SpliceExpr>(NextArg.Value))
                                {
                                    if (!AppendSpliceTypeSequence(RemSplice, NextArg.Span, AllElems))
                                    {
                                        Result = Error;
                                        return;
                                    }
                                    continue;
                                }
                                std::vector<core::Name> RemPacks;
                                std::size_t RemLen = 0U;
                                if (!Resolver.Services.CollectExprPacks || !Resolver.Services.CollectExprPacks(NextArg.Value, Frame.Input.Scope, RemPacks, RemLen, Frame.Source, NextArg.Span))
                                {
                                    Result = Error;
                                    return;
                                }
                                for (std::size_t E = 0U; E < RemLen; ++E)
                                {
                                    const ScopeId ElemScope = Session.nameResolver().createScope(Frame.Input.Scope, OwnerMod, ScopeKind::TemplateParams);
                                    for (const core::Name PName : RemPacks)
                                    {
                                        if (const auto Bound = lookupBoundTemplateArg(Session, Frame.Input.Scope, PName); Bound && Bound->isPack())
                                        {
                                            Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = Bound->packElements()[E];
                                        }
                                    }
                                    const hir::TypeId ElemTy = Resolver.resolveTypeExpr(NextArg.Value, ElemScope, Frame.Input.Hygiene, TypePositionKind::TupleElement, Frame.Input.Subst, Frame.Input.Comptime);
                                    if (!ElemTy.valid() || ElemTy == Error)
                                    {
                                        Result = Error;
                                        return;
                                    }
                                    AllElems.push_back(ElemTy);
                                }
                            }
                            else
                            {
                                const hir::TypeId ElemTy = Resolver.resolveTypeExpr(NextArg.Value, Frame.Input.Scope, Frame.Input.Hygiene, TypePositionKind::TupleElement, Frame.Input.Subst, Frame.Input.Comptime);
                                if (!ElemTy.valid() || ElemTy == Error)
                                {
                                    Result = Error;
                                    return;
                                }
                                AllElems.push_back(ElemTy);
                            }
                        }
                        Result = Session.typeTable().internTuple(AllElems);
                        Frame.Compound.reset();
                        return;
                    }
                }
                const auto* Expr = Target.Arguments[Target.Elements.size()].Value;
                const auto* Element = selectedTypeSyntax(Expr, Frame.Input.Scope, Frame.Source);
                const auto Position = Target.HandleTemplate.valid() ? TypePositionKind::GeneralTypeExpr : Target.Constructor == BuiltinTypeConstructor::Tuple ? TypePositionKind::TupleElement
                                                                                                                                                              : TypePositionKind::ArrayOrSliceElement;
                if (!Element)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Frame.Source, Expr->getSourceRange(), "non-type expression in " + std::string(typePositionContextName(Position)));
                    Result = Error;
                    return;
                }
                Next = Frame.Input.child(Element, Position);
            }

            void finishCompound(NodeFrame& Frame)
            {
                auto& Target = *Frame.Compound;
                auto& Types = Session.typeTable();
                if (Target.HandleTemplate.valid())
                {
                    INK_RETURN_IF(Result == Error);
                    const bool Task = Session.wellKnownItems().identify(Target.HandleTemplate) == WellKnownItemKind::TaskType;
                    const CoroutineItem Check{Result, Task, Frame.Source, Target.Arguments.front().Span};
                    if (Resolver.Deferred)
                    {
                        Resolver.Deferred->CoroutineItems.push_back(Check);
                    }
                    else if (!Resolver.validateCoroutineItem(Check))
                    {
                        Result = Error;
                        return;
                    }
                    const auto* HandleHdr = Session.findLoadedDeclHeader(Target.HandleTemplate);
                    const bool HasRealTemplate = HandleHdr != nullptr && HandleHdr->IsTemplate && (HandleHdr->AstDecl != nullptr || Session.getSourceModule(ModuleId{Target.HandleTemplate.ModuleIndex}) == nullptr || Session.findTemplateSkeleton(Target.HandleTemplate) != nullptr);
                    if (HasRealTemplate && Resolver.Services.InstantiateGenericType)
                    {
                        const hir::TypeId Inst = Resolver.Services.InstantiateGenericType(Target.HandleTemplate, Target.Arguments, Frame.Input.Scope, Frame.Source, Frame.Input.Node->getSourceRange(), Session.diagEmitter().inSfinaeTrap());
                        Result = Inst.valid() ? Inst : Error;
                        return;
                    }
                    Result = instantiateCoroutineHandle(Session, Target.HandleTemplate, Result);
                    return;
                }
                if (Target.Constructor == BuiltinTypeConstructor::Tuple)
                {
                    Target.Elements.push_back(Result);
                    if (Target.Elements.size() != Target.Arguments.size())
                    {
                        requestElement(Frame);
                        return;
                    }
                    Result = Types.internTuple(Target.Elements);
                }
                else if (Target.Constructor == BuiltinTypeConstructor::Array)
                {
                    const auto Count = Resolver.Services.evaluateConstant(Target.Arguments[1].Value, Types.builtinSizeInt(hir::Signedness::Unsigned), Frame.Input.Scope, Frame.Source);
                    const auto Length = Count ? Session.constValPool().get(*Count).intValue().tryGetUInt64() : std::nullopt;
                    Result = Length ? Types.internArray(Result, *Length) : Error;
                }
                else
                {
                    Result = Types.internSlice(Result, Target.Constructor == BuiltinTypeConstructor::MutSlice ? hir::Qualifier::Mut : hir::Qualifier::Const);
                    return;
                }

                // Even an alias or an indirect use must name a representable object.
                // Validate the compound itself, without following pointers as by-value edges.
                INK_RETURN_IF(Result == Error);
                const auto Span = Frame.Input.Node->getSourceRange();
                if (Resolver.Deferred)
                {
                    auto& Queries = Session.queryEngine();
                    Resolver.Deferred->Layouts.push_back({Result, Frame.Source, Span, Queries.currentQuery()});
                    Queries.recordDependency(QueryKey::makeType(QueryKind::TypeLayoutCompute, Result), Frame.Source, Span);
                }
                else if (Types.requiresTargetLayout(Result) && !Resolver.Layouts.validateLayout(Result, Frame.Source, Span))
                {
                    Result = Error;
                }
            }

            void finishNode(NodeFrame& Frame)
            {
                const auto& Input = Frame.Input;
                const auto* Node = Input.Node;
                if (const auto* Pointer = ast::dynCast<ast::PointerType>(Node))
                {
                    Result = Session.typeTable().internPointer(Result, Pointer->IsConst ? hir::Qualifier::Const : hir::Qualifier::Mut);
                }
                else if (const auto* Reference = ast::dynCast<ast::ReferenceType>(Node))
                {
                    Result = Session.typeTable().internReference(Result, Reference->IsConst ? hir::Qualifier::Const : hir::Qualifier::Mut);
                }
                else if (Frame.Compound)
                {
                    finishCompound(Frame);
                    INK_RETURN_IF(Next.has_value());
                }
                else if (Frame.Function)
                {
                    const auto& Func = *ast::cast<ast::FuncType>(Node);
                    if (Frame.Function->Params.size() < Func.Params.size())
                    {
                        Frame.Function->Params.push_back({Result});
                        requestFunctionChild(Frame, Func);
                        return;
                    }
                    Result = finishFunction(Frame, Func);
                    Frame.Function.reset();
                }
                if (Result != Error && !Resolver.validateTypeForPosition(Result, Input.Position, Input.Comptime, Frame.Source, Node->getSourceRange()))
                {
                    Result = Error;
                }
            }

            void beginFunction(NodeFrame& Frame, const ast::FuncType& Node)
            {
                const auto Attributes = Resolver.Services.Attributes.readFunctionTypeAttributes(Node, Frame.Input.Scope, Frame.Source);
                INK_RETURN_IF(!Attributes);
                Frame.Function.emplace(Session.lintScopes(), Attributes->AllowMask, Attributes->Abi);
                if (Node.HasCVariadic && Node.Spelling == ast::FuncTypeSpelling::FuncPtr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedCVariadic>(Frame.Source, Node.VariadicSpan, hir::describeAbi(Attributes->Abi).DisplayName);
                    return;
                }
                Frame.Function->Params.reserve(Node.Params.size());
                requestFunctionChild(Frame, Node);
            }

            void requestFunctionChild(NodeFrame& Frame, const ast::FuncType& Node)
            {
                const auto Index = Frame.Function->Params.size();
                if (Index < Node.Params.size() && Node.Params[Index].IsPackExpansion)
                {
                    // Expand all remaining FuncType params (handling pack expansion `func(A, Ts..., B) -> R`).
                    const ModuleId OwnerMod = Session.nameResolver().scope(Frame.Input.Scope).OwnerModule;
                    for (std::size_t P = Index; P < Node.Params.size(); ++P)
                    {
                        if (Node.Params[P].IsPackExpansion)
                        {
                            const auto* NamedP = Node.Params[P].Type ? ast::dynCast<ast::NamedType>(Node.Params[P].Type) : nullptr;
                            const auto* SpliceP = (NamedP && NamedP->Segments.size() == 1U) ? NamedP->Segments[0].splice() : nullptr;
                            if (SpliceP != nullptr)
                            {
                                std::optional<ComptimeValue> Val;
                                if (SpliceP->Substitution.isBound())
                                {
                                    if (const CodeSubstitutionSlot* Slot = Session.findCodeSubstitution(SpliceP->Substitution, false); Slot != nullptr && Slot->CapturedPayload.valid())
                                    {
                                        Val = Session.constValPool().get(Slot->CapturedPayload);
                                    }
                                }
                                else if (SpliceP->Inner != nullptr)
                                {
                                    if (const auto ValId = Resolver.Services.evaluateConstant(SpliceP->Inner, hir::TypeId{}, Frame.Input.Scope, Frame.Source))
                                    {
                                        Val = Session.constValPool().get(*ValId);
                                    }
                                }
                                if (!Val.has_value())
                                {
                                    Result = Error;
                                    return;
                                }
                                const auto& SeqTy = Session.typeTable().get(Val->Type);
                                if ((SeqTy.Kind != hir::SemTypeKind::Array && SeqTy.Kind != hir::SemTypeKind::Slice && SeqTy.Kind != hir::SemTypeKind::Tuple) || Val->Kind != ComptimeValueKind::Aggregate)
                                {
                                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Frame.Source, Node.Params[P].Span, "sequence of Type or type", sema::formatTypeName(Session, Val->Type));
                                    Result = Error;
                                    return;
                                }
                                const HygieneId SiteHyg = Frame.Input.Hygiene.valid() ? Frame.Input.Hygiene : Session.hygieneTable().rootHygieneForModule(OwnerMod);
                                for (const ComptimeValue& Elem : Val->Elements)
                                {
                                    if (Elem.Kind == ComptimeValueKind::MetaType)
                                    {
                                        Frame.Function->Params.push_back({Elem.metaTypeValue()});
                                    }
                                    else if (Elem.Kind == ComptimeValueKind::CodeFragment)
                                    {
                                        if (!Resolver.Services.SpliceCodeFragment)
                                        {
                                            Result = Error;
                                            return;
                                        }
                                        auto One = Resolver.Services.SpliceCodeFragment(CodeFragmentId{Elem.BlobOrFragmentId}, ast::CodeSlotKind::Type, SiteHyg, OwnerMod, SpliceP->DollarTokenOrdinal, Frame.Source, Node.Params[P].Span);
                                        if (!One)
                                        {
                                            Session.diagEmitter().emitErrorDiagnostic(std::move(One.error()));
                                            Result = Error;
                                            return;
                                        }
                                        const hir::TypeId PTy = Resolver.resolveTypeNode(One->Slot.Type, Frame.Input.Scope, One->AppliedHygiene, TypePositionKind::ValueParam, Frame.Input.Subst, false);
                                        if (!PTy.valid() || PTy == Error)
                                        {
                                            Result = Error;
                                            return;
                                        }
                                        Frame.Function->Params.push_back({PTy});
                                    }
                                    else
                                    {
                                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Frame.Source, Node.Params[P].Span, "Type", sema::formatTypeName(Session, Elem.Type));
                                        Result = Error;
                                        return;
                                    }
                                }
                                continue;
                            }
                            std::vector<core::Name> PackNames;
                            std::size_t Len = 0U;
                            if (!Resolver.Services.CollectTypePacks || !Resolver.Services.CollectTypePacks(Node.Params[P].Type, Frame.Input.Scope, PackNames, Len, Frame.Source, Node.Params[P].Span))
                            {
                                Result = Error;
                                return;
                            }
                            for (std::size_t E = 0U; E < Len; ++E)
                            {
                                const ScopeId ElemScope = Session.nameResolver().createScope(Frame.Input.Scope, OwnerMod, ScopeKind::TemplateParams);
                                for (const core::Name PName : PackNames)
                                {
                                    if (const auto Bound = lookupBoundTemplateArg(Session, Frame.Input.Scope, PName); Bound && Bound->isPack())
                                    {
                                        Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = Bound->packElements()[E];
                                    }
                                }
                                const hir::TypeId PTy = Resolver.resolveTypeNode(Node.Params[P].Type, ElemScope, Frame.Input.Hygiene, TypePositionKind::ValueParam, Frame.Input.Subst, false);
                                if (!PTy.valid() || PTy == Error)
                                {
                                    Result = Error;
                                    return;
                                }
                                Frame.Function->Params.push_back({PTy});
                            }
                        }
                        else
                        {
                            const hir::TypeId PTy = Resolver.resolveTypeNode(Node.Params[P].Type, Frame.Input.Scope, Frame.Input.Hygiene, TypePositionKind::ValueParam, Frame.Input.Subst, false);
                            if (!PTy.valid() || PTy == Error)
                            {
                                Result = Error;
                                return;
                            }
                            Frame.Function->Params.push_back({PTy});
                        }
                    }
                    // Resolve return type and finish function directly so Frame.Function->Params.size() vs Node.Params.size() never desyncs!
                    const hir::TypeId RetTy = Resolver.resolveTypeNode(Node.ReturnType, Frame.Input.Scope, Frame.Input.Hygiene, TypePositionKind::ReturnType, Frame.Input.Subst, false);
                    if (!RetTy.valid() || RetTy == Error)
                    {
                        Result = Error;
                        return;
                    }
                    Result = RetTy;
                    Result = finishFunction(Frame, Node);
                    Frame.Function.reset();
                    return;
                }
                const bool IsParam = Index < Node.Params.size();
                Next = Frame.Input.child(IsParam ? Node.Params[Index].Type : Node.ReturnType, IsParam ? TypePositionKind::ValueParam : TypePositionKind::ReturnType);
                Next->Comptime = false;
            }

            hir::TypeId finishFunction(const NodeFrame& Frame, const ast::FuncType& Node)
            {
                hir::SemFuncSig Sig;
                Sig.Abi = Frame.Function->Abi;
                Sig.Spelling = Node.Spelling;
                Sig.IsCVariadic = Node.HasCVariadic;
                Sig.Params = Frame.Function->Params;
                Sig.ReturnType = Result;
                const auto Convention = hir::toCallingConvention(Sig.Abi);
                const bool UnsupportedVariadic = Node.HasCVariadic && !Session.target().supportsVariadicCallingConvention(Convention) && Session.target().supportsCallingConvention(Convention);
                const auto Span = UnsupportedVariadic ? Node.VariadicSpan : Node.getSourceRange();
                if (Resolver.Deferred && Sig.Abi != hir::AbiKind::Ink)
                {
                    // The convention is known now, but a callback may refer back to
                    // the very record whose fields are being resolved.
                    INK_RETURN_IF(!Resolver.Ffi.checkFunctionConvention(Sig, Frame.Source, Span), Error);
                    const auto Type = Session.typeTable().internFunc(Sig);
                    auto& Queries = Session.queryEngine();
                    Resolver.Deferred->Callbacks.push_back({Type, Frame.Source, Span, Queries.currentQuery()});
                    // The owning query finishes before the layout barrier. Keep
                    // its edges to the same inputs the deferred validator reads.
                    for (const auto& Param : Sig.Params)
                    {
                        Queries.recordDependency(QueryKey::makeType(QueryKind::FfiSafetyCheck, Param.Type), Frame.Source, Span);
                    }
                    if (Sig.ReturnType != Session.typeTable().builtinVoid())
                    {
                        Queries.recordDependency(QueryKey::makeType(QueryKind::FfiSafetyCheck, Sig.ReturnType), Frame.Source, Span);
                    }
                    return Type;
                }
                INK_RETURN_IF(!Resolver.Ffi.checkExternalFuncSignature({}, Sig, Frame.Source, Span), Error);
                return Session.typeTable().internFunc(Sig);
            }

            TypeResolver& Resolver;
            SemaSession& Session;
            const hir::TypeId Error;
            hir::TypeId Result;
            std::optional<Request> Next;
            std::deque<std::variant<AliasFrame, NodeFrame>> Frames;
    };

    hir::TypeId TypeResolver::resolveTypeNode(const frontend::ast::TypeNode* Node, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst, bool InsideComptimeContext)
    {
        Resolution Work(*this);
        Work.Next = Resolution::Request{Node, Scope, RefHygiene, Position, ActiveSubst, InsideComptimeContext};
        return Work.run();
    }

    hir::TypeId TypeResolver::resolveTypeExpr(const frontend::ast::Expr* Expr, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst, bool InsideComptimeContext)
    {
        Resolution Work(*this);
        const auto* Node = Work.selectedTypeSyntax(Expr, Scope, sourceForScope(Session, Scope));
        if (Node == nullptr && Expr != nullptr)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(sourceForScope(Session, Scope), Expr->getSourceRange(), "non-type expression in " + std::string(typePositionContextName(Position)));
        }
        return resolveTypeNode(Node, Scope, RefHygiene, Position, ActiveSubst, InsideComptimeContext);
    }

    hir::TypeId TypeResolver::resolveTypeAlias(hir::DefId AliasDef, const hir::MonomorphKey* InstanceKey, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        Resolution Work(*this);
        Work.beginAlias(AliasDef, InstanceKey, UseSource, UseSpan);
        return Work.run();
    }

    namespace
    {
        NamedTarget lookupNamedType(TypeResolver& Resolver, SemaSession& Session, const ast::NamedType& Node, ScopeId Scope, HygieneId RefHygiene)
        {
            INK_RETURN_IF(Node.Segments.empty(), Session.typeTable().builtinError());

            const core::SourceId Source = sourceForScope(Session, Scope);

            const auto Unsupported = [&](core::SourceRange Span, std::string_view Description)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Span, Description);
                return Session.typeTable().builtinError();
            };

            // Handle TypeHeadSegment splice `$(T)` (accepts MetaType or Code[CodeKind.Type]; rejects string/other with INK-S0351).
            if (Node.Segments.size() == 1U && Node.Segments[0].splice() != nullptr)
            {
                const auto* Splice = Node.Segments[0].splice();
                std::optional<ComptimeValue> Val;
                if (Splice->Substitution.isBound())
                {
                    if (const CodeSubstitutionSlot* Slot = Session.findCodeSubstitution(Splice->Substitution, false); Slot != nullptr && Slot->CapturedPayload.valid())
                    {
                        Val = Session.constValPool().get(Slot->CapturedPayload);
                    }
                }
                else if (Splice->Inner != nullptr)
                {
                    if (const auto ValId = Resolver.services().evaluateConstant(Splice->Inner, hir::TypeId{}, Scope, Source))
                    {
                        Val = Session.constValPool().get(*ValId);
                    }
                }
                INK_RETURN_IF(!Val.has_value(), Session.typeTable().builtinError());
                if (Val->Kind == ComptimeValueKind::MetaType)
                {
                    return Val->metaTypeValue();
                }
                if (Val->Kind == ComptimeValueKind::CodeFragment)
                {
                    const ModuleId OwnerMod = Session.nameResolver().scope(Scope).OwnerModule;
                    const HygieneId SiteHyg = RefHygiene.valid() ? RefHygiene : Session.hygieneTable().rootHygieneForModule(OwnerMod);
                    INK_RETURN_IF(!Resolver.services().SpliceCodeFragment, Session.typeTable().builtinError());
                    auto Spliced = Resolver.services().SpliceCodeFragment(CodeFragmentId{Val->BlobOrFragmentId}, ast::CodeSlotKind::Type, SiteHyg, OwnerMod, Splice->DollarTokenOrdinal, Source, Node.getSourceRange());
                    if (!Spliced)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                        return Session.typeTable().builtinError();
                    }
                    return Resolver.resolveTypeNode(Spliced->Slot.Type, Scope, Spliced->AppliedHygiene, TypePositionKind::GeneralTypeExpr, nullptr, true);
                }
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Node.getSourceRange(), "Type", formatTypeName(Session, Val->Type));
                return Session.typeTable().builtinError();
            }

            // Resolve any dynamic identifier segments `$#(name)` in type paths into concrete identifier segments.
            bool HasDynamicSeg = false;
            for (const auto& Segment : Node.Segments)
            {
                if (Segment.name() != nullptr && Segment.name()->isDynamicIdent())
                {
                    HasDynamicSeg = true;
                    break;
                }
            }
            if (HasDynamicSeg)
            {
                std::vector<ast::TypeSegment> ResolvedSegs;
                ResolvedSegs.reserve(Node.Segments.size());
                for (const auto& Segment : Node.Segments)
                {
                    if (Segment.name() != nullptr && Segment.name()->isDynamicIdent() && Segment.name()->dynamicIdent() != nullptr)
                    {
                        const auto* Dyn = Segment.name()->dynamicIdent();
                        std::optional<hir::ConstValId> ValId;
                        if (Dyn->Substitution.isBound())
                        {
                            if (const CodeSubstitutionSlot* Slot = Session.findCodeSubstitution(Dyn->Substitution, true); Slot != nullptr && Slot->CapturedPayload.valid())
                            {
                                ValId = Slot->CapturedPayload;
                            }
                        }
                        else if (Dyn->NameExpr != nullptr)
                        {
                            ValId = Resolver.services().evaluateConstant(Dyn->NameExpr, Session.typeTable().builtinString(), Scope, Source);
                        }
                        INK_RETURN_IF(!ValId.has_value() || !Resolver.services().ResolveDynamicIdent, Session.typeTable().builtinError());
                        auto Res = Resolver.services().ResolveDynamicIdent(*ValId, false, RefHygiene, Source, Dyn->getSourceRange());
                        if (!Res)
                        {
                            Session.diagEmitter().emitErrorDiagnostic(std::move(Res.error()));
                            return Session.typeTable().builtinError();
                        }
                        ResolvedSegs.push_back(ast::TypeSegment{ast::DeclName::makeIdentifier(Res->Name, Dyn->getSourceRange()), Segment.Suffixes, Segment.Span});
                    }
                    else
                    {
                        ResolvedSegs.push_back(Segment);
                    }
                }
                const auto* ResolvedNode = Session.syntheticAstContext().make<ast::NamedType>(Session.syntheticAstContext().copySpan(ResolvedSegs), Node.getSourceRange());
                return lookupNamedType(Resolver, Session, *ResolvedNode, Scope, RefHygiene);
            }

            const auto& Leaf = Node.Segments.back();
            for (const auto& Segment : Node.Segments)
            {
                INK_RETURN_IF(Segment.name() == nullptr || !Segment.name()->isIdentifier(), Unsupported(Segment.Span, "dynamic name in type path"));
            }

            const auto& Names = core::NamePool::instance();
            const auto LeafName = Leaf.name()->identifier();
            const auto LeafText = Names.text(LeafName);

            const auto ResolveConstructor = [&](BuiltinTypeConstructor Constructor) -> NamedTarget
            {
                INK_RETURN_IF(Leaf.Suffixes.empty(), Unsupported(Leaf.Span, "builtin type constructor requires an argument list"));
                const auto& Suffix = Leaf.Suffixes.front();
                const auto* Args = Suffix.genericArgs();
                INK_RETURN_IF(Args == nullptr, Unsupported(Suffix.Span, "type suffix"));
                INK_RETURN_IF(Leaf.Suffixes.size() > 1U, Unsupported(Leaf.Suffixes[1].Span, "additional suffix on a builtin type constructor"));
                for (const auto& Arg : *Args)
                {
                    if (Arg.Label.has_value())
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaNamedArgOnBuiltinType>(Source, Arg.Span, LeafText);
                        return Session.typeTable().builtinError();
                    }
                }
                const auto Expected = Constructor == BuiltinTypeConstructor::Array ? 2U : 1U;
                INK_RETURN_IF(Constructor != BuiltinTypeConstructor::Tuple && Args->size() != Expected, Unsupported(Suffix.Span, "builtin type argument list"));
                for (const auto& Arg : *Args)
                {
                    INK_RETURN_IF((Constructor != BuiltinTypeConstructor::Tuple && Arg.IsPackExpansion) || !Arg.Value, Unsupported(Arg.Span, "builtin type argument"));
                }
                return CompoundTarget{Constructor, *Args, {}};
            };

            const auto ResolveBuiltinPrimitiveOrNamed = [&]() -> std::optional<NamedTarget>
            {
                const auto& Types = Session.typeTable();
                const hir::TypeId Builtin = Types.lookupBuiltin(LeafText);
                if (Builtin.valid())
                {
                    if (Builtin == Types.builtinString())
                    {
                        if (!Session.wellKnownItems().isBound(WellKnownItemKind::StringType))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Node.getSourceRange(), builtinStringPath());
                            return Types.builtinError();
                        }
                    }
                    INK_RETURN_IF(!Leaf.Suffixes.empty(), Unsupported(Leaf.Suffixes.front().Span, "type suffix"));
                    return Builtin;
                }
                if (const auto Ctor = builtinConstructor(LeafText); Ctor.has_value())
                {
                    INK_RETURN_IF(*Ctor == BuiltinTypeConstructor::Array || *Ctor == BuiltinTypeConstructor::Tuple || *Ctor == BuiltinTypeConstructor::Code, ResolveConstructor(*Ctor));
                    INK_RETURN_IF(*Ctor == BuiltinTypeConstructor::Slice && Session.wellKnownItems().isBound(WellKnownItemKind::SliceType), ResolveConstructor(BuiltinTypeConstructor::Slice));
                    INK_RETURN_IF(*Ctor == BuiltinTypeConstructor::MutSlice && Session.wellKnownItems().isBound(WellKnownItemKind::MutSliceType), ResolveConstructor(BuiltinTypeConstructor::MutSlice));
                }
                return std::nullopt;
            };

            const auto ResolveDeclTarget = [&](hir::DefId TargetDef, const ast::TypeSegment& Seg, bool IsLeafSegment) -> std::optional<NamedTarget>
            {
                if (IsLeafSegment)
                {
                    if (const auto WellKnown = Session.wellKnownItems().identify(TargetDef); WellKnown.has_value())
                    {
                        if (*WellKnown == WellKnownItemKind::TaskType || *WellKnown == WellKnownItemKind::GeneratorType || *WellKnown == WellKnownItemKind::AsyncGeneratorType)
                        {
                            const auto* Args = Leaf.Suffixes.size() == 1U ? Leaf.Suffixes.front().genericArgs() : nullptr;
                            if (!Args || Args->size() != 1U || Args->front().Label || Args->front().IsPackExpansion || !Args->front().Value)
                            {
                                if (*WellKnown == WellKnownItemKind::TaskType)
                                {
                                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedTaskResult>(Source, Leaf.Span, LeafText, "expected one task result type");
                                }
                                else
                                {
                                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidGeneratorType>(Source, Leaf.Span, LeafText, "expected one generator element type");
                                }
                                return Session.typeTable().builtinError();
                            }
                            return CompoundTarget{std::nullopt, *Args, {}, TargetDef};
                        }
                        INK_RETURN_IF(*WellKnown == WellKnownItemKind::SliceType, ResolveConstructor(BuiltinTypeConstructor::Slice));
                        INK_RETURN_IF(*WellKnown == WellKnownItemKind::MutSliceType, ResolveConstructor(BuiltinTypeConstructor::MutSlice));
                        if (*WellKnown == WellKnownItemKind::StringType)
                        {
                            INK_RETURN_IF(!Leaf.Suffixes.empty(), Unsupported(Leaf.Suffixes.front().Span, "type suffix"));
                            return Session.typeTable().builtinString();
                        }
                    }
                }
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDef);
                INK_RETURN_IF(Header == nullptr, std::nullopt);
                if (Header->Kind == SemDeclKind::Attribute)
                {
                    const auto LoadedAttr = Session.unwrapModuleLoad(Session.getAttributeDef(TargetDef));
                    if (!LoadedAttr || *LoadedAttr == nullptr || !(*LoadedAttr)->CompanionRecordStructDef.valid())
                    {
                        return Session.typeTable().builtinError();
                    }
                    TargetDef = (*LoadedAttr)->CompanionRecordStructDef;
                    Header = Session.findLoadedDeclHeader(TargetDef);
                    INK_RETURN_IF(Header == nullptr, std::nullopt);
                }
                if (Header->IsTemplate && (Header->Kind == SemDeclKind::TypeAlias || Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface))
                {
                    if (Seg.Suffixes.size() == 1U && Seg.Suffixes[0].genericArgs() != nullptr && Resolver.services().InstantiateGenericType)
                    {
                        const hir::TypeId Inst = Resolver.services().InstantiateGenericType(TargetDef, *Seg.Suffixes[0].genericArgs(), Scope, Source, Seg.Span, Session.diagEmitter().inSfinaeTrap());
                        return Inst.valid() ? Inst : Session.typeTable().builtinError();
                    }
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(Source, Seg.Span, core::NamePool::instance().text(Header->Name), "generic type requires template arguments");
                    return Session.typeTable().builtinError();
                }
                if (Header->Kind == SemDeclKind::TypeAlias)
                {
                    INK_RETURN_IF(!Seg.Suffixes.empty(), Unsupported(Seg.Suffixes.front().Span, "type suffix"));
                    return TargetDef;
                }
                if (Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface)
                {
                    INK_RETURN_IF(!Seg.Suffixes.empty(), Unsupported(Seg.Suffixes.front().Span, "type suffix"));
                    hir::TypeFlags InitFlags = Header->IsOpaqueFfi ? hir::TypeFlags::IsOpaqueFfi : hir::TypeFlags::None;
                    if (Header->Kind == SemDeclKind::Interface)
                    {
                        InitFlags |= hir::TypeFlags::IsInterface;
                    }
                    else if (Header->Kind == SemDeclKind::Class)
                    {
                        InitFlags |= hir::TypeFlags::IsClass;
                    }
                    return Session.typeTable().internNominal(TargetDef, InitFlags);
                }
                return std::nullopt;
            };

            const auto& UseScope = Session.nameResolver().scope(Scope);
            const auto ResolveNestedChain = [&](hir::TypeId CurrentType, std::size_t NextIdx) -> NamedTarget
            {
                VisibilityChecker Visibility(Session);
                VisibilityAccessContext Access{.FromModule = UseScope.OwnerModule};
                for (std::size_t Idx = NextIdx; Idx < Node.Segments.size(); ++Idx)
                {
                    const auto& Seg = Node.Segments[Idx];
                    const core::Name SegName = Seg.name()->identifier();
                    const bool IsLast = Idx + 1U == Node.Segments.size();
                    hir::DefId MemberDef;
                    const hir::MonomorphKey* MemberHost = nullptr;
                    for (hir::TypeId Cur = CurrentType; Cur.valid() && !MemberDef.valid();)
                    {
                        const auto& CurVal = Session.typeTable().get(Cur);
                        const hir::DefId NominalDef = CurVal.NominalDef;
                        const ExpandedContainer* Members = NominalDef.valid() ? Session.findExpandedContainer(NominalDef, CurVal.InstanceKey) : nullptr;
                        if (Members != nullptr)
                        {
                            Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, NominalDef, CurVal.InstanceKey), Source, Seg.Span);
                            const auto& Symbols = Session.nameResolver().scope(Members->ContainerScope).Symbols;
                            if (const auto It = Symbols.find(SegName); It != Symbols.end() && !It->second.empty())
                            {
                                MemberDef = It->second.front().Def;
                                MemberHost = CurVal.InstanceKey;
                                break;
                            }
                        }
                        const auto* CurInfo = Session.layoutTable().findNominalInfo(Cur);
                        Cur = CurInfo ? CurInfo->DirectBaseType : hir::TypeId{};
                    }
                    if (!MemberDef.valid())
                    {
                        const auto VisibleExt = Session.unwrapModuleLoad(Session.extendRegistry().visibleExtensionsFor(UseScope.OwnerModule, std::nullopt));
                        INK_RETURN_IF(!VisibleExt, Session.typeTable().builtinError());
                        if (const auto* OwnerMod = Session.getSourceModule(UseScope.OwnerModule))
                        {
                            Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, OwnerMod->moduleDef()), Source, Seg.Span);
                        }
                        for (const ModuleId ActMod : Session.extendRegistry().activatedSourcesOf(UseScope.OwnerModule))
                        {
                            if (const auto* SrcAct = Session.getSourceModule(ActMod))
                            {
                                Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, SrcAct->moduleDef()), Source, Seg.Span);
                            }
                        }
                        hir::DefId HiddenPrivate;
                        std::vector<hir::DefId> ExtMatches;
                        for (hir::TypeId Cur = CurrentType; Cur.valid() && ExtMatches.empty();)
                        {
                            for (const hir::DefId ExtDef : *VisibleExt)
                            {
                                const auto* ExtMembers = Resolver.matchExtension(ExtDef, Cur, UseScope.OwnerModule, Source, Seg.Span);
                                if (!ExtMembers)
                                {
                                    continue;
                                }
                                const auto& Syms = Session.nameResolver().scope(ExtMembers->ContainerScope).Symbols;
                                if (const auto It = Syms.find(SegName); It != Syms.end())
                                {
                                    for (const auto& Entry : It->second)
                                    {
                                        const auto* MHdr = Session.findLoadedDeclHeader(Entry.Def);
                                        if (MHdr == nullptr || MHdr->Kind != SemDeclKind::TypeAlias)
                                        {
                                            continue;
                                        }
                                        if (Visibility.canAccess(Entry.Def, Access))
                                        {
                                            ExtMatches.push_back(Entry.Def);
                                            MemberHost = ExtMembers->InstanceKey;
                                        }
                                        else if (!HiddenPrivate.valid())
                                        {
                                            HiddenPrivate = Entry.Def;
                                        }
                                    }
                                }
                            }
                            const auto* CurInfo = Session.layoutTable().findNominalInfo(Cur);
                            Cur = CurInfo ? CurInfo->DirectBaseType : hir::TypeId{};
                        }
                        if (ExtMatches.size() > 1U)
                        {
                            std::vector<core::DiagnosticRelatedInformation> Notes;
                            for (const hir::DefId Cand : ExtMatches)
                            {
                                if (const auto* CandHdr = Session.findLoadedDeclHeader(Cand))
                                {
                                    const auto* CandMod = Session.getModule(ModuleId{Cand.ModuleIndex});
                                    const std::string Desc = CandMod ? "from extension in module '" + std::string(CandMod->canonicalPath()) + "'" : "from extension";
                                    Notes.push_back({core::DiagnosticRelatedKind::ConflictCandidate, CandHdr->Origin.Source, CandHdr->Origin.Span, {{core::DiagnosticArgumentName::FunctionName, std::string(Names.text(SegName))}, {core::DiagnosticArgumentName::Description, Desc}}});
                                }
                            }
                            Session.diagEmitter().emitError<core::DiagnosticKind::SemaAmbiguousOverload>(Source, Seg.Span, Notes, Names.text(SegName));
                            return Session.typeTable().builtinError();
                        }
                        if (ExtMatches.size() == 1U)
                        {
                            MemberDef = ExtMatches.front();
                        }
                        else if (HiddenPrivate.valid())
                        {
                            INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(HiddenPrivate, Access, Source, Seg.Span), Session.typeTable().builtinError());
                        }
                    }
                    if (!MemberDef.valid())
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Seg.Span, Names.text(SegName));
                        return Session.typeTable().builtinError();
                    }
                    INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(MemberDef, Access, Source, Seg.Span), Session.typeTable().builtinError());
                    if (const auto* Header = Session.findLoadedDeclHeader(MemberDef); MemberHost && Header && Header->Kind == SemDeclKind::TypeAlias && !Header->IsTemplate)
                    {
                        const auto Alias = Resolver.resolveTypeAlias(MemberDef, MemberHost, Source, Seg.Span);
                        if (IsLast || Alias == Session.typeTable().builtinError())
                        {
                            return Alias;
                        }
                        CurrentType = Alias;
                        continue;
                    }
                    const auto Resolved = ResolveDeclTarget(MemberDef, Seg, IsLast);
                    if (!Resolved)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Seg.Span, Names.text(SegName));
                        return Session.typeTable().builtinError();
                    }
                    if (IsLast)
                    {
                        return *Resolved;
                    }
                    if (const auto* TypeVal = std::get_if<hir::TypeId>(&*Resolved))
                    {
                        CurrentType = *TypeVal;
                    }
                    else if (const auto* AliasDef = std::get_if<hir::DefId>(&*Resolved))
                    {
                        CurrentType = Resolver.resolveTypeAlias(*AliasDef, nullptr, Source, Seg.Span);
                        INK_RETURN_IF(CurrentType == Session.typeTable().builtinError(), Session.typeTable().builtinError());
                    }
                    else
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Seg.Span, Names.text(SegName));
                        return Session.typeTable().builtinError();
                    }
                }
                return CurrentType;
            };

            // Check bound template parameters first (handles T, T.Item, Ts...[0])!
            if (Node.Segments[0].name() != nullptr && Node.Segments[0].name()->isIdentifier())
            {
                const core::Name HeadName = Node.Segments[0].name()->identifier();
                if (const auto BoundArg = lookupBoundTemplateArg(Session, Scope, HeadName))
                {
                    if (BoundArg->isType())
                    {
                        if (Node.Segments.size() == 1U)
                        {
                            INK_RETURN_IF(!Leaf.Suffixes.empty(), Unsupported(Leaf.Suffixes.front().Span, "type suffix"));
                            return BoundArg->typeArg();
                        }
                        return ResolveNestedChain(BoundArg->typeArg(), 1U);
                    }
                    if (BoundArg->isPack() && Node.Segments[0].Suffixes.size() == 1U && Node.Segments[0].Suffixes[0].packIndex() != nullptr)
                    {
                        const ast::Expr* IdxExpr = Node.Segments[0].Suffixes[0].packIndex();
                        const auto IdxVal = Resolver.services().evaluateConstant(IdxExpr, Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned), Scope, Source);
                        INK_RETURN_IF(!IdxVal, Session.typeTable().builtinError());
                        const auto RawIdx = Session.constValPool().get(*IdxVal).intValue().tryGetUInt64();
                        INK_RETURN_IF(!RawIdx, Session.typeTable().builtinError());
                        const auto CheckedIdx = Resolver.services().CheckPackIndex ? Resolver.services().CheckPackIndex(BoundArg->packElements().size(), *RawIdx, Source, Node.Segments[0].Suffixes[0].Span) : std::nullopt;
                        INK_RETURN_IF(!CheckedIdx, Session.typeTable().builtinError());
                        const auto& ElemArg = BoundArg->packElements()[*CheckedIdx];
                        INK_RETURN_IF(!ElemArg.isType(), Unsupported(Node.getSourceRange(), "non-type pack element in type position"));
                        if (Node.Segments.size() == 1U)
                        {
                            return ElemArg.typeArg();
                        }
                        return ResolveNestedChain(ElemArg.typeArg(), 1U);
                    }
                }
            }

            // Check Phase1Binding for template body / independent default-arg SyntaxRoot (definition-site binding wins over caller names!).
            if (Node.Segments.size() == 1U)
            {
                if (const Phase1Binding* P1 = lookupPhase1TypeBinding(Session, Scope, &Node, Leaf.Span); P1 != nullptr && P1->Kind == Phase1BindingKind::ResolvedEntity && P1->ResolvedDef.valid())
                {
                    if (const auto Resolved = ResolveDeclTarget(P1->ResolvedDef, Leaf, true); Resolved.has_value())
                    {
                        return *Resolved;
                    }
                }
            }

            if (Node.Segments.size() == 1U)
            {
                const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Scope, LeafName, RefHygiene, UseScope.CurrentOrder));
                INK_RETURN_IF(!Lookup, Session.typeTable().builtinError());
                if (Lookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
                {
                    Session.queryEngine().recordExpansionWait(Lookup->PendingProducers, Scope, LeafName, RefHygiene, Source, Leaf.Span);
                    return Session.typeTable().builtinError();
                }
                if (Lookup->Kind == LookupOutcomeKind::AmbiguousModuleAndSymbol)
                {
                    const ModuleInterface* OwnerMod = Session.getModule(UseScope.OwnerModule);
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaImportAmbiguousModuleOrSymbol>(Source, Leaf.Span, LeafText, OwnerMod != nullptr ? OwnerMod->canonicalPath() : std::string_view{});
                    return Session.typeTable().builtinError();
                }
                if (Lookup->Kind == LookupOutcomeKind::SelfType)
                {
                    INK_RETURN_IF(!Leaf.Suffixes.empty(), Unsupported(Leaf.Suffixes.front().Span, "type suffix"));
                    return Lookup->SelfType;
                }
                if (Lookup->Kind == LookupOutcomeKind::Decls && !Lookup->Decls.empty())
                {
                    if (const auto Resolved = ResolveDeclTarget(Lookup->Decls.front(), Leaf, true); Resolved.has_value())
                    {
                        return *Resolved;
                    }
                }
                else if (Lookup->Kind == LookupOutcomeKind::NotFound)
                {
                    if (const auto Builtin = ResolveBuiltinPrimitiveOrNamed(); Builtin.has_value())
                    {
                        return *Builtin;
                    }
                }
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Leaf.Span, LeafText);
                return Session.typeTable().builtinError();
            }

            std::vector<core::Name> SegNames;
            std::vector<core::SourceRange> SegSpans;
            SegNames.reserve(Node.Segments.size());
            SegSpans.reserve(Node.Segments.size());
            for (const auto& Segment : Node.Segments)
            {
                SegNames.push_back(Segment.name()->identifier());
                SegSpans.push_back(Segment.Span);
            }

            const auto Qual = Session.unwrapModuleLoad(Session.nameResolver().resolveQualifiedPath(Scope, SegNames, RefHygiene, UseScope.CurrentOrder, Source, Node.getSourceRange()));
            INK_RETURN_IF(!Qual, Session.typeTable().builtinError());
            if (Qual->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
            {
                const core::Name BlockedName = Qual->FailedSegmentIndex < SegNames.size() ? SegNames[Qual->FailedSegmentIndex] : SegNames.back();
                Session.queryEngine().recordExpansionWait(Qual->PendingProducers, Scope, BlockedName, RefHygiene, Source, Node.getSourceRange(), Qual->TargetModule);
                return Session.typeTable().builtinError();
            }
            INK_RETURN_IF(diagnoseQualifiedLookupFailure(Session, *Qual, SegNames, Source, Node.getSourceRange(), SegSpans), Session.typeTable().builtinError());
            if (Qual->Kind == LookupOutcomeKind::Decls && !Qual->Decls.empty())
            {
                const bool AllConsumed = Qual->ConsumedSegments == Node.Segments.size();
                for (std::size_t PrefixIdx = 0U; PrefixIdx + 1U < Qual->ConsumedSegments; ++PrefixIdx)
                {
                    INK_RETURN_IF(!Node.Segments[PrefixIdx].Suffixes.empty(), Unsupported(Node.Segments[PrefixIdx].Suffixes.front().Span, "suffix on an intermediate type path segment"));
                }
                if (const auto Resolved = ResolveDeclTarget(Qual->Decls.front(), Node.Segments[Qual->ConsumedSegments - 1U], AllConsumed); Resolved.has_value())
                {
                    if (AllConsumed)
                    {
                        return *Resolved;
                    }
                    hir::TypeId BaseType;
                    if (const auto* TypeVal = std::get_if<hir::TypeId>(&*Resolved))
                    {
                        BaseType = *TypeVal;
                    }
                    else if (const auto* AliasDef = std::get_if<hir::DefId>(&*Resolved))
                    {
                        BaseType = Resolver.resolveTypeAlias(*AliasDef, nullptr, Source, Node.Segments[Qual->ConsumedSegments - 1U].Span);
                        INK_RETURN_IF(BaseType == Session.typeTable().builtinError(), Session.typeTable().builtinError());
                    }
                    if (BaseType.valid())
                    {
                        return ResolveNestedChain(BaseType, Qual->ConsumedSegments);
                    }
                }
            }
            else if (Qual->Kind == LookupOutcomeKind::NotFound && Qual->TargetModule.has_value() && Qual->FailedSegmentIndex + 1U == Node.Segments.size())
            {
                for (std::size_t PrefixIdx = 0U; PrefixIdx + 1U < Node.Segments.size(); ++PrefixIdx)
                {
                    INK_RETURN_IF(!Node.Segments[PrefixIdx].Suffixes.empty(), Unsupported(Node.Segments[PrefixIdx].Suffixes.front().Span, "suffix on an intermediate type path segment"));
                }
                if (const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath); BuiltinMod.has_value() && *Qual->TargetModule == *BuiltinMod)
                {
                    if (const auto Builtin = ResolveBuiltinPrimitiveOrNamed(); Builtin.has_value())
                    {
                        return *Builtin;
                    }
                }
            }
            else if (!Qual->RootWasModuleNamespace)
            {
                const auto RootLookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Scope, SegNames[0], RefHygiene, UseScope.CurrentOrder));
                INK_RETURN_IF(!RootLookup, Session.typeTable().builtinError());
                if (RootLookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
                {
                    Session.queryEngine().recordExpansionWait(RootLookup->PendingProducers, Scope, SegNames[0], RefHygiene, Source, SegSpans[0]);
                    return Session.typeTable().builtinError();
                }
                hir::TypeId BaseType;
                if (RootLookup->Kind == LookupOutcomeKind::SelfType)
                {
                    BaseType = RootLookup->SelfType;
                }
                else if (RootLookup->Kind == LookupOutcomeKind::Decls && !RootLookup->Decls.empty())
                {
                    if (const auto Resolved = ResolveDeclTarget(RootLookup->Decls.front(), Node.Segments[0], false))
                    {
                        if (const auto* TypeVal = std::get_if<hir::TypeId>(&*Resolved))
                        {
                            BaseType = *TypeVal;
                        }
                        else if (const auto* AliasDef = std::get_if<hir::DefId>(&*Resolved))
                        {
                            BaseType = Resolver.resolveTypeAlias(*AliasDef, nullptr, Source, Node.Segments[0].Span);
                            INK_RETURN_IF(BaseType == Session.typeTable().builtinError(), Session.typeTable().builtinError());
                        }
                    }
                }
                else if (RootLookup->Kind == LookupOutcomeKind::NotFound)
                {
                    const hir::TypeId Builtin = Session.typeTable().lookupBuiltin(Names.text(SegNames[0]));
                    if (Builtin.valid())
                    {
                        BaseType = Builtin;
                    }
                }
                if (BaseType.valid())
                {
                    return ResolveNestedChain(BaseType, 1U);
                }
            }

            const std::size_t MissingIdx = std::min(Qual->FailedSegmentIndex, Node.Segments.size() - 1U);
            const auto& Missing = Node.Segments[MissingIdx];
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Missing.Span, Names.text(Missing.name()->identifier()));
            return Session.typeTable().builtinError();
        }
    } // namespace

    const DeclAttrSummary* TypeResolver::readDeclarationAttributes(const SemDeclHeader& Header)
    {
        return Services.Attributes.readDeclarationAttributes(Header);
    }

    void TypeResolver::beginNominalResolution()
    {
        Deferred.emplace();
    }

    bool TypeResolver::finishNominalResolution()
    {
        // Aliases and field types are resolved before the nominal graph has
        // propagated non-movable and compile-time-only flags to aggregates.
        const auto Checks = std::move(*Deferred);
        Deferred.reset();
        bool Valid = !Session.options().Cancel.isCancelled();
        for (const auto& Item : Checks.CoroutineItems)
        {
            Valid &= !Session.options().Cancel.isCancelled() && validateCoroutineItem(Item);
        }
        std::vector<QueryKey> Rejected;
        const auto Validate = [&](const auto& Items, const auto& Check)
        {
            for (const auto& Item : Items)
            {
                if (Item.Owner && Session.queryEngine().statusOf(*Item.Owner) != QueryStatus::Completed)
                {
                    Valid = false;
                    continue;
                }
                if (Session.options().Cancel.isCancelled() || !Check(Item))
                {
                    Valid = false;
                    if (Item.Owner)
                    {
                        Rejected.push_back(*Item.Owner);
                    }
                }
            }
        };
        // The first use supplies the diagnostic range. Subsequent uses share the
        // same layout query result but must still withdraw every rejected owner.
        Validate(Checks.Layouts, [&](const DeferredTypeCheck& Item)
                 {
                     return !Session.typeTable().requiresTargetLayout(Item.Type) || Layouts.validateLayout(Item.Type, Item.Source, Item.Span);
                 });
        Validate(Checks.Callbacks, [&](const DeferredTypeCheck& Item)
                 {
                     return Ffi.checkExternalFuncSignature({}, *Session.typeTable().get(Item.Type).FuncSig, Item.Source, Item.Span);
                 });
        // Diagnose all use sites before withdrawing provisional declaration results.
        for (const auto& Owner : Rejected)
        {
            Session.queryEngine().invalidateSubgraph(Owner);
        }
        return Valid;
    }

    bool TypeResolver::validateCoroutineItem(const CoroutineItem& Check) const
    {
        const auto& Item = Session.typeTable().get(Check.Type);
        const bool Reference = Item.Kind == hir::SemTypeKind::Reference;
        const bool Void = Item.Kind == hir::SemTypeKind::Void;
        const bool Concrete = !hir::hasTypeFlag(Item.Flags, hir::TypeFlags::IsComptimeOnly | hir::TypeFlags::IsOpaqueFfi | hir::TypeFlags::IsInterface | hir::TypeFlags::IsNonMovable);
        INK_RETURN_IF(Check.Task && Void, true);
        INK_RETURN_IF(Concrete && (Check.Task || (!Reference && !Void)), true);
        if (Check.Task)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedTaskResult>(Check.Source, Check.Span, formatTypeName(Check.Type), "expected void, a runtime reference or a movable runtime value");
        }
        else
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidGeneratorType>(Check.Source, Check.Span, formatTypeName(Check.Type), "a generator element must be a movable runtime value");
        }
        return false;
    }

    bool TypeResolver::expandParameterSyntax(const SemDeclHeader& Header, const hir::MonomorphKey* Instance, ScopeId EffectiveScope, const ExpandedSignatureSyntax*& Syntax)
    {
        Syntax = Header.SignatureSyntax;
        if (Syntax && (!Syntax->Owner.Instance || Syntax->Owner.Instance == Instance))
        {
            if (!Instance || std::ranges::none_of(Syntax->Params, [](const auto& Segment)
                                                  {
                                                      return Segment.Deferred;
                                                  }))
            {
                return true;
            }
        }
        const auto* Prepared = Syntax;
        const auto* FnAst = frontend::ast::cast<frontend::ast::FuncDecl>(Header.AstDecl);
        Syntax = nullptr;
        if (std::ranges::none_of(FnAst->Params.Params, [](const auto& Param)
                                 {
                                     return Param.isSplice();
                                 }))
        {
            return true;
        }
        bool SigOk = true;
        bool HasSplicedCVariadic = Prepared ? Prepared->HasCVariadic : FnAst->Params.HasCVariadic;
        using Item = SignatureItem<frontend::ast::Param>;
        using Segment = SignatureSegment<frontend::ast::Param>;
        std::vector<Segment> Segments;
        std::vector<std::size_t> Offsets;
        std::vector<Item> Items;
        std::vector<frontend::ast::Param> ExpandedParams;
        for (const frontend::ast::Param& RawParam : FnAst->Params.Params)
        {
            Offsets.push_back(Items.size());
            if (Prepared && Segments.size() < Prepared->Params.size() && !Prepared->Params[Segments.size()].Deferred)
            {
                const auto& Segment = Prepared->Params[Segments.size()];
                Segments.push_back(Segment);
                for (const auto& Entry : Segment.Items)
                {
                    ExpandedParams.push_back(*Entry.Syntax);
                    Items.push_back(Entry);
                }
                continue;
            }
            if (!RawParam.isSplice())
            {
                Segments.push_back({{&RawParam, Header.Hygiene, Header.Origin.ExpansionChain}, false, {}});
                ExpandedParams.push_back(RawParam);
                Items.push_back(Segments.back().Source);
                continue;
            }
            Segments.push_back({{&RawParam, Header.Hygiene, Header.Origin.ExpansionChain}, false, {}});
            const auto* Splice = RawParam.splice();
            if (Splice == nullptr || Splice->Splice == nullptr)
            {
                SigOk = false;
                continue;
            }
            if (!Instance && Header.IsTemplate && referencesTemplateParameter(Session, Splice->Splice->Inner, EffectiveScope))
            {
                Segments.back().Deferred = true;
                ExpandedParams.push_back(RawParam);
                Items.push_back(Segments.back().Source);
                continue;
            }
            std::optional<hir::ConstValId> ValId;
            if (Splice->Splice->Substitution.isBound())
            {
                if (const CodeSubstitutionSlot* Slot = Session.findCodeSubstitution(Splice->Splice->Substitution, false); Slot != nullptr && Slot->CapturedPayload.valid())
                {
                    ValId = Slot->CapturedPayload;
                }
            }
            else if (Splice->Splice->Inner != nullptr)
            {
                const hir::TypeId ExpTy = Splice->IsPackExpansion ? hir::TypeId{} : Session.typeTable().builtinCodeFragment(ast::CodeSlotKind::Param);
                ValId = Services.evaluateConstant(Splice->Splice->Inner, ExpTy, EffectiveScope, Header.Origin.Source);
            }
            if (!ValId.has_value())
            {
                SigOk = false;
                continue;
            }
            const ComptimeValue& Val = Session.constValPool().get(*ValId);
            const ModuleId OwnerMod{Header.Def.ModuleIndex};
            const HygieneId SiteHyg = Header.Hygiene.valid() ? Header.Hygiene : Session.hygieneTable().rootHygieneForModule(OwnerMod);
            if (Splice->IsPackExpansion)
            {
                if (!Services.SpliceCodeSequence)
                {
                    SigOk = false;
                    continue;
                }
                auto Spliced = Services.SpliceCodeSequence(*ValId, ast::CodeSlotKind::Param, SiteHyg, OwnerMod, Splice->Splice->DollarTokenOrdinal, Header.Origin.Source, RawParam.Span);
                if (!Spliced)
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                    SigOk = false;
                    continue;
                }
                for (const auto& One : *Spliced)
                {
                    HasSplicedCVariadic |= One.Slot.Params.HasCVariadic;
                    for (const auto& SubP : One.Slot.Params.Params)
                    {
                        ExpandedParams.push_back(SubP);
                        Items.push_back({&SubP, One.AppliedHygiene, Header.Origin.ExpansionChain});
                    }
                }
            }
            else
            {
                if (Val.Kind != ComptimeValueKind::CodeFragment)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Header.Origin.Source, RawParam.Span, "Param", sema::formatTypeName(Session, Val.Type));
                    SigOk = false;
                    continue;
                }
                if (!Services.SpliceCodeFragment)
                {
                    SigOk = false;
                    continue;
                }
                auto Spliced = Services.SpliceCodeFragment(CodeFragmentId{Val.BlobOrFragmentId}, ast::CodeSlotKind::Param, SiteHyg, OwnerMod, Splice->Splice->DollarTokenOrdinal, Header.Origin.Source, RawParam.Span);
                if (!Spliced)
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                    SigOk = false;
                    continue;
                }
                HasSplicedCVariadic |= Spliced->Slot.Params.HasCVariadic;
                for (const auto& SubP : Spliced->Slot.Params.Params)
                {
                    ExpandedParams.push_back(SubP);
                    Items.push_back({&SubP, Spliced->AppliedHygiene, Header.Origin.ExpansionChain});
                }
            }
        }
        INK_RETURN_IF(!SigOk, false);
        auto& Arena = Session.hirArena();
        const auto Flat = Arena.copySlice(std::span<const frontend::ast::Param>(ExpandedParams));
        for (std::size_t P = 0; P < Items.size(); ++P)
        {
            Items[P].Syntax = &Flat[P];
        }
        const auto ItemSlice = Arena.copySlice(std::span<const Item>(Items));
        Offsets.push_back(Items.size());
        for (std::size_t S = 0; S < Segments.size(); ++S)
        {
            Segments[S].Items = ItemSlice.subspan(Offsets[S], Offsets[S + 1U] - Offsets[S]);
        }
        auto* Result = Arena.create<ExpandedSignatureSyntax>();
        Result->Owner = {Header.Def, Instance};
        Result->Params = Arena.copySlice(std::span<const Segment>(Segments));
        Result->FlattenedParams = Flat;
        Result->HasCVariadic = HasSplicedCVariadic;
        Syntax = Result;
        return true;
    }

    // Apply after modifier inference, alias substitution and forward-mode binding.
    bool TypeResolver::checkParameterDefault(const SemParamDetail& Param, core::SourceId Source, core::SourceRange Span)
    {
        if (Param.DefaultAst)
        {
            const auto& Type = Session.typeTable().get(Param.Type);
            if (Type.Kind == hir::SemTypeKind::Reference && !Type.IsConstQual)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaMutRefParamDefaultForbidden>(Source, Span, Param.Name != core::NAME_None ? core::NamePool::instance().text(Param.Name) : "_");
                return false;
            }
        }
        return true;
    }

    bool TypeResolver::resolveFuncSignature(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, ScopeId OverrideScope)
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(FuncDef);
        INK_RETURN_IF(Header == nullptr || (Header->IsTemplate && InstanceKey == nullptr) || Header->AstDecl == nullptr, true);
        const bool IsDecorator = Header->Kind == SemDeclKind::Decorator;
        INK_RETURN_IF(Header->AstDecl->getKind() != frontend::ast::DeclKind::Func && (!IsDecorator || !InstanceKey), true);
        if (InstanceKey != nullptr)
        {
            const QueryKey Key = QueryKey::makeDecl(QueryKind::DeclSignature, FuncDef, InstanceKey);
            QueryGuard Guard(Session.queryEngine(), Key, Header->Origin.Source, Header->Origin.Span);
            if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
            {
                return true;
            }
            if (Guard.enterResult() != QueryEnterResult::Entered)
            {
                return false;
            }
            if (IsDecorator)
            {
                const auto* Base = Session.findFunctionDetail(FuncDef);
                INK_RETURN_IF(!Base || !OverrideScope.valid(), false);
                auto Detail = *Base;
                std::vector<hir::SemFuncParam> Params;
                for (auto& Param : Detail.Signature.Params)
                {
                    Param.DefinitionScope = OverrideScope;
                    if (!Param.Type.valid())
                    {
                        Param.Type = resolveTypeNode(Param.TypeSyntax, OverrideScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
                        INK_RETURN_IF(!Param.Type.valid() || Param.Type == Session.typeTable().builtinError(), false);
                    }
                    Params.push_back({Param.Type});
                }
                Detail.Signature.CanonicalSig.Params = Session.hirArena().copySlice(std::span<const hir::SemFuncParam>(Params));
                Session.storeFunctionDetail(FuncDef, std::move(Detail), InstanceKey);
                return Guard.finish(QueryOutcome::SuccessShareable) == QueryStatus::Completed;
            }
            const bool Ok = computeFuncSignature(*Header, InstanceKey, OverrideScope);
            return Guard.finish(Ok ? QueryOutcome::SuccessShareable : QueryOutcome::Failure) == QueryStatus::Completed && Ok;
        }
        const auto Compute = [&]()
        {
            return computeFuncSignature(*Header, nullptr, OverrideScope);
        };
        return runBoolQuery(Session, QueryKind::DeclSignature, *Header, Compute);
    }

    ScopeId TypeResolver::signatureScope(const SemDeclHeader& Header, const hir::MonomorphKey* InstanceKey, ScopeId OverrideScope)
    {
        // Build effective substitution scope when instantiating a generic function or method.
        ScopeId EffectiveScope = OverrideScope.valid() ? OverrideScope : Header.LexicalScope;
        if (!OverrideScope.valid() && InstanceKey != nullptr)
        {
            std::vector<const hir::MonomorphKey*> Chain;
            for (const hir::MonomorphKey* Cur = InstanceKey; Cur != nullptr; Cur = Cur->ParentInstance)
            {
                Chain.push_back(Cur);
            }
            std::reverse(Chain.begin(), Chain.end());
            ScopeId CurScope = Header.LexicalScope;
            for (const hir::MonomorphKey* Frame : Chain)
            {
                const TemplateSkeleton* Skel = Session.findTemplateSkeleton(Frame->TemplateDef);
                if (Skel != nullptr && Frame == Chain.front() && Skel->DefinitionScope.valid())
                {
                    CurScope = Skel->DefinitionScope;
                }
                const ScopeId Next = Session.nameResolver().createScope(CurScope, ModuleId{Frame->TemplateDef.ModuleIndex}, ScopeKind::TemplateParams, Frame->TemplateDef);
                auto& Node = Session.nameResolver().scope(Next);
                Node.ActiveInstance = Frame;
                Node.ActiveSkeleton = Skel;
                Node.ActiveSyntaxRoot = SyntaxRootId{0U};
                if (Skel != nullptr)
                {
                    for (std::size_t I = 0U; I < Skel->Params.size() && I < Frame->CanonicalArgs.size(); ++I)
                    {
                        Node.BoundTemplateArgs[Skel->Params[I].Name] = Frame->CanonicalArgs[I];
                    }
                }
                CurScope = Next;
            }
            EffectiveScope = CurScope;
        }

        return EffectiveScope;
    }

    std::optional<std::vector<ScopeId>> TypeResolver::packParameterScopes(const SemDeclHeader& Header, ScopeId EffectiveScope, const ast::Param& ParamNode)
    {
        std::vector<core::Name> PackNames;
        std::size_t Len = 0U;
        if (!Services.CollectParamPacks || !Services.CollectParamPacks(ParamNode, EffectiveScope, PackNames, Len, Header.Origin.Source, ParamNode.Span))
        {
            return std::nullopt;
        }
        std::vector<ScopeId> Scopes;
        Scopes.reserve(Len);
        for (std::size_t E = 0U; E < Len; ++E)
        {
            const ScopeId ElemScope = Session.nameResolver().createScope(EffectiveScope, ModuleId{Header.Def.ModuleIndex}, ScopeKind::TemplateParams);
            Session.nameResolver().scope(ElemScope).ActiveSkeleton = Session.nameResolver().scope(EffectiveScope).ActiveSkeleton;
            Session.nameResolver().scope(ElemScope).ActiveSyntaxRoot = Session.nameResolver().scope(EffectiveScope).ActiveSyntaxRoot;
            for (const core::Name PName : PackNames)
            {
                if (const auto Bound = lookupBoundTemplateArg(Session, EffectiveScope, PName); Bound && Bound->isPack())
                {
                    Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = Bound->packElements()[E];
                }
            }
            Scopes.push_back(ElemScope);
        }
        return Scopes;
    }

    SemSignatureDetail TypeResolver::resolvePartialSignature(const SemDeclHeader& Header, const ast::FuncDecl& Function, const hir::MonomorphKey* HostInstance)
    {
        // Method reflection substitutes the host without creating a function instance.
        std::unordered_set<core::Name> Unbound;
        if (const auto* Skeleton = Session.findTemplateSkeleton(Header.Def))
        {
            for (const auto& Item : Skeleton->Params)
            {
                Unbound.insert(Item.Name);
            }
        }
        else if (const auto* Template = Function.modifiers().Template)
        {
            for (const auto& Item : Template->Params)
            {
                if (const auto* Normal = Item.normal(); Normal && Normal->Name.isIdentifier())
                {
                    Unbound.insert(Normal->Name.identifier());
                }
            }
        }
        // The expanded nominal scope also binds Self and member aliases.
        const auto* Owner = Header.OwnerDef.valid() ? Session.findExpandedContainer(Header.OwnerDef, HostInstance) : nullptr;
        auto Scope = Owner ? Owner->ContainerScope : Header.LexicalScope;
        if (HostInstance && (!Owner || !Session.nameResolver().scope(Scope).BoundSelfType.valid()))
        {
            // Fixed-layout coroutine handles share the uninstantiated container.
            // Keep its declarations immutable and substitute the concrete host here.
            Scope = signatureScope(Header, HostInstance, {});
            if (const auto Self = Session.typeTable().findNominal(Header.OwnerDef, HostInstance))
            {
                Session.nameResolver().scope(Scope).BoundSelfType = *Self;
            }
        }
        const bool Comptime = Header.IsComptime || HostInstance != nullptr;
        SemSignatureDetail Result;
        for (const auto& Item : Function.Params.Params)
        {
            const auto* Normal = Item.normal();
            if (!Normal)
            {
                continue;
            }
            SemParamDetail Param;
            Param.IsAnonymous = Normal->Name.isDiscard();
            Param.Name = Normal->Name.isIdentifier() ? Normal->Name.identifier() : core::NAME_None;
            Param.IsPack = Normal->IsPack;
            Param.IsForward = Normal->IsForward;
            Param.DefaultAst = Normal->DefaultValue;
            if (typeMentionsAnyName(Normal->Type, Unbound))
            {
                Result.Params.push_back(Param);
                continue;
            }
            const auto Position = Param.IsForward ? TypePositionKind::ForwardParam : TypePositionKind::ValueParam;
            if (Param.IsPack)
            {
                if (const auto Scopes = packParameterScopes(Header, Scope, Item))
                {
                    for (const auto ElementScope : *Scopes)
                    {
                        Param.Type = resolveTypeNode(Normal->Type, ElementScope, Header.Hygiene, Position, HostInstance, Comptime);
                        Result.Params.push_back(Param);
                    }
                }
                continue;
            }
            Param.Type = resolveTypeNode(Normal->Type, Scope, Header.Hygiene, Position, HostInstance, Comptime);
            Result.Params.push_back(Param);
        }
        if (!typeMentionsAnyName(Function.ReturnType, Unbound))
        {
            Result.CanonicalSig.ReturnType = Function.ReturnType ? resolveTypeNode(Function.ReturnType, Scope, Header.Hygiene, TypePositionKind::ReturnType, HostInstance, Comptime) : Session.typeTable().builtinVoid();
        }
        return Result;
    }

    bool TypeResolver::computeFuncSignature(const SemDeclHeader& Header, const hir::MonomorphKey* InstanceKey, ScopeId OverrideScope)
    {
        const auto* FnAst = frontend::ast::cast<frontend::ast::FuncDecl>(Header.AstDecl);
        const auto* OwnerHeader = Header.OwnerDef.valid() ? Session.findLoadedDeclHeader(Header.OwnerDef) : nullptr;
        const bool IsInterfaceMethod = OwnerHeader != nullptr && OwnerHeader->Kind == SemDeclKind::Interface;
        const bool Coroutine = Header.IsAsync || Header.IsGenerator;
        const bool ValidCoroutineKind = Header.Kind == SemDeclKind::Function || Header.Kind == SemDeclKind::Method || Header.Kind == SemDeclKind::ExplicitInterfaceImplMethod;
        if (Coroutine && (Header.IsComptime || (!FnAst->Body && !IsInterfaceMethod) || !ValidCoroutineKind))
        {
            if (Header.IsGenerator)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidGeneratorDeclaration>(Header.Origin.Source, FnAst->modifiers().GeneratorSpan, "expected a runtime function or method with a body");
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidAsyncDeclaration>(Header.Origin.Source, FnAst->modifiers().AsyncSpan, "expected a runtime function or method with a body");
            }
            return false;
        }

        const ScopeId EffectiveScope = signatureScope(Header, InstanceKey, OverrideScope);
        const hir::MonomorphKey* HostInstanceKey = (InstanceKey != nullptr && Header.IsTemplate) ? InstanceKey->ParentInstance : InstanceKey;
        const auto OwnerWellKnown = Header.OwnerDef.valid() ? Session.wellKnownItems().identify(Header.OwnerDef) : std::nullopt;
        bool OwnerIsComptimeOnly = OwnerWellKnown.has_value() && WellKnownItems::isComptimeOnlyBuiltinKind(*OwnerWellKnown);
        if (!OwnerIsComptimeOnly && Header.OwnerDef.valid())
        {
            if (const auto OwnerNom = Session.typeTable().findNominal(Header.OwnerDef, HostInstanceKey))
            {
                OwnerIsComptimeOnly = hir::hasTypeFlag(Session.typeTable().get(*OwnerNom).Flags, hir::TypeFlags::IsComptimeOnly);
            }
        }
        const bool AllowComptimeTypes = Header.IsComptime || InstanceKey != nullptr || OwnerIsComptimeOnly;

        SemFunctionDetail Detail;
        Detail.HasBody = FnAst->Body != nullptr;
        Detail.IsComptimeOnly = Header.IsComptime || OwnerIsComptimeOnly;
        Detail.IsAbstract = IsInterfaceMethod && !Detail.HasBody;
        const auto* InstanceAttrs = InstanceKey ? Session.findInstantiatedAttrs(Header.Def, InstanceKey) : nullptr;
        const auto* Attrs = InstanceAttrs ? InstanceAttrs->DecodedAttrs : readDeclarationAttributes(Header);
        // Continue checking independent parameter and return type errors.
        bool SigOk = Attrs != nullptr || !Header.requiresAttributeDecode();
        Detail.IsNoReturn = Attrs != nullptr && Attrs->IsNoReturn;
        Detail.IsVirtual = Attrs != nullptr && Attrs->IsVirtual;
        Detail.IsOverride = Attrs != nullptr && Attrs->IsOverride;
        Detail.IsFinal = Attrs != nullptr && Attrs->IsFinal;
        Detail.Signature.CanonicalSig.Abi = Attrs != nullptr && Attrs->HasExplicitAbi ? Attrs->ExplicitAbi : hir::AbiKind::Ink;
        Detail.Signature.CanonicalSig.IsCVariadic = FnAst->Params.HasCVariadic;

        if (Header.Kind == SemDeclKind::ExplicitInterfaceImplMethod && FnAst->ExplicitInterfaceQualifier != nullptr)
        {
            Detail.ExplicitInterfaceSyntax = FnAst->ExplicitInterfaceQualifier;
            Detail.ExplicitInterfaceType = resolveTypeNode(FnAst->ExplicitInterfaceQualifier, EffectiveScope, Header.Hygiene, TypePositionKind::GeneralTypeExpr, HostInstanceKey, false);
            if (Detail.ExplicitInterfaceType == Session.typeTable().builtinError())
            {
                SigOk = false;
            }
        }

        if (IsInterfaceMethod)
        {
            const std::string_view IfaceName = OwnerHeader->Name != core::NAME_None ? core::NamePool::instance().text(OwnerHeader->Name) : "<interface>";
            const std::string_view MethodName = Header.Name != core::NAME_None ? core::NamePool::instance().text(Header.Name) : "<method>";
            if (Header.IsStatic || Header.IsComptime || !FnAst->Receiver || FnAst->Receiver->Modifier == ast::RefModifierKind::None || FnAst->Params.HasCVariadic || (Attrs != nullptr && (Attrs->HasExplicitAbi || Attrs->IsLinkImport || Attrs->IsLinkExport || Attrs->IsVirtual || Attrs->IsFinal)))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInterfaceMethodInvalidDecl>(Header.Origin.Source, Header.Origin.Span, IfaceName, MethodName, "interface methods must be non-static runtime methods taking '&self' or '&const self'");
                SigOk = false;
            }
        }

        Detail.Signature.ReturnTypeSyntax = FnAst->ReturnType;
        const bool IsExtendMethod = OwnerHeader != nullptr && OwnerHeader->Kind == SemDeclKind::Extend;
        const ValidatedExtend* OwnerExtend = IsExtendMethod ? Session.findValidatedExtend(Header.OwnerDef) : nullptr;
        if (IsExtendMethod && OwnerExtend != nullptr && OwnerExtend->ConcreteTargetType.valid())
        {
            const auto& TargetInfo = Session.typeTable().get(OwnerExtend->ConcreteTargetType);
            const bool IsBuiltinTarget = TargetInfo.Kind != hir::SemTypeKind::Nominal && TargetInfo.Kind != hir::SemTypeKind::NominalInstance;
            const std::string_view MethodName = Header.Name != core::NAME_None ? core::NamePool::instance().text(Header.Name) : std::string_view{};
            const auto* ExtMod = Session.getModule(ModuleId{Header.Def.ModuleIndex});
            const bool IsCoreModule = ExtMod != nullptr && ExtMod->packageName() == core::CoreModulePath;
            if (IsBuiltinTarget && isKnownProtocolName(MethodName) && !IsCoreModule)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinProtocolExtendForbidden>(Header.Origin.Source, Header.Origin.Span, MethodName, formatTypeName(OwnerExtend->ConcreteTargetType));
                SigOk = false;
            }
        }
        if (FnAst->Receiver)
        {
            std::optional<hir::TypeId> Owner;
            const SemDeclHeader* TargetNominalHeader = OwnerHeader;
            if (IsExtendMethod)
            {
                if (OwnerExtend != nullptr && OwnerExtend->ConcreteTargetType.valid())
                {
                    Owner = OwnerExtend->ConcreteTargetType;
                }
                else if (HostInstanceKey != nullptr)
                {
                    if (const auto* ExtCont = Session.findExpandedContainer(Header.OwnerDef, HostInstanceKey); ExtCont != nullptr && Session.nameResolver().scope(ExtCont->ContainerScope).BoundSelfType.valid())
                    {
                        Owner = Session.nameResolver().scope(ExtCont->ContainerScope).BoundSelfType;
                    }
                }
                if (Owner.has_value())
                {
                    const auto& TargetInfo = Session.typeTable().get(*Owner);
                    if (hir::hasTypeFlag(TargetInfo.Flags, hir::TypeFlags::IsOpaqueFfi))
                    {
                        const std::string_view MethodName = Header.Name != core::NAME_None ? core::NamePool::instance().text(Header.Name) : "<method>";
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendForbiddenMember>(Header.Origin.Source, Header.Origin.Span, "instance method on opaque type", MethodName);
                        SigOk = false;
                    }
                    TargetNominalHeader = TargetInfo.NominalDef.valid() ? Session.findLoadedDeclHeader(TargetInfo.NominalDef) : nullptr;
                }
            }
            else if (OwnerWellKnown == WellKnownItemKind::StringType)
            {
                Owner = Session.typeTable().builtinString();
            }
            else if ((OwnerWellKnown == WellKnownItemKind::SliceType || OwnerWellKnown == WellKnownItemKind::MutSliceType) && HostInstanceKey != nullptr && HostInstanceKey->CanonicalArgs.size() == 1U && HostInstanceKey->CanonicalArgs[0].isType())
            {
                Owner = Session.typeTable().internSlice(HostInstanceKey->CanonicalArgs[0].typeArg(), OwnerWellKnown == WellKnownItemKind::MutSliceType ? hir::Qualifier::Mut : hir::Qualifier::Const);
            }
            else
            {
                Owner = Session.typeTable().findNominal(Header.OwnerDef, HostInstanceKey);
            }
            INK_RETURN_IF(!Owner, false);
            const auto Modifier = FnAst->Receiver->Modifier;
            auto& Sig = Detail.Signature;
            Sig.HasReceiver = true;
            Sig.ReceiverIsMutRef = Modifier == ast::RefModifierKind::Ref;
            Sig.ReceiverIsConstRef = Modifier == ast::RefModifierKind::ConstRef;
            Sig.ReceiverIsByValue = Modifier == ast::RefModifierKind::None;
            Sig.CanonicalSig.ReceiverType = Sig.ReceiverIsByValue ? *Owner : Session.typeTable().internReference(*Owner, Sig.ReceiverIsConstRef ? hir::Qualifier::Const : hir::Qualifier::Mut);
            if (Sig.ReceiverIsByValue && TargetNominalHeader != nullptr && TargetNominalHeader->Kind == SemDeclKind::Class)
            {
                const auto* OwnerAttrs = readDeclarationAttributes(*TargetNominalHeader);
                if (OwnerAttrs == nullptr || !OwnerAttrs->IsFinal)
                {
                    const std::string_view ClassName = TargetNominalHeader->Name != core::NAME_None ? core::NamePool::instance().text(TargetNominalHeader->Name) : "<class>";
                    const std::string_view MethodName = Header.Name != core::NAME_None ? core::NamePool::instance().text(Header.Name) : "<method>";
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaNonFinalClassByValueSelf>(Header.Origin.Source, Header.Origin.Span, ClassName, MethodName);
                    SigOk = false;
                }
            }
        }

        std::vector<hir::SemFuncParam> CanonicalParams;
        std::unordered_set<core::Name> SeenParamNames;
        std::size_t NextForwardIdx = 0U;
        const auto ForwardModes = InstanceKey != nullptr ? InstanceKey->ForwardModes : std::span<const hir::ForwardMode>{};
        const auto ApplyForwardMode = [&](hir::TypeId BaseTy) -> hir::TypeId
        {
            if (NextForwardIdx < ForwardModes.size())
            {
                const hir::ForwardMode Mode = ForwardModes[NextForwardIdx++];
                if (Mode == hir::ForwardMode::MutRef)
                {
                    return Session.typeTable().internReference(BaseTy, hir::Qualifier::Mut);
                }
                if (Mode == hir::ForwardMode::ConstRef)
                {
                    return Session.typeTable().internReference(BaseTy, hir::Qualifier::Const);
                }
            }
            return BaseTy;
        };
        const auto*& Syntax = Detail.Signature.Syntax;
        INK_RETURN_IF(!expandParameterSyntax(Header, InstanceKey, EffectiveScope, Syntax), false);
        const auto ExpandedParams = Syntax ? Syntax->FlattenedParams : FnAst->Params.Params;
        Detail.Signature.CanonicalSig.IsCVariadic = Syntax ? Syntax->HasCVariadic : FnAst->Params.HasCVariadic;
        for (const frontend::ast::Param& ParamNode : ExpandedParams)
        {
            const frontend::ast::NormalParam* Normal = ParamNode.normal();
            if (Normal == nullptr)
            {
                SigOk = false;
                continue;
            }
            if (Normal->IsPack)
            {
                if (InstanceKey == nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaPackExpansionWithoutPack>(Header.Origin.Source, ParamNode.Span);
                    SigOk = false;
                    continue;
                }
                const auto Scopes = packParameterScopes(Header, EffectiveScope, ParamNode);
                if (!Scopes)
                {
                    SigOk = false;
                    continue;
                }
                for (const ScopeId ElemScope : *Scopes)
                {
                    hir::TypeId ElemTy = resolveTypeNode(Normal->Type, ElemScope, Header.Hygiene, Normal->IsForward ? TypePositionKind::ForwardParam : TypePositionKind::ValueParam, InstanceKey, AllowComptimeTypes);
                    if (ElemTy == Session.typeTable().builtinError())
                    {
                        SigOk = false;
                        continue;
                    }
                    if (Normal->IsForward)
                    {
                        if (Session.typeTable().get(ElemTy).Kind == hir::SemTypeKind::Reference)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidForwardParam>(Header.Origin.Source, ParamNode.Span, Normal->Name.isIdentifier() ? core::NamePool::instance().text(Normal->Name.identifier()) : "_");
                            SigOk = false;
                            continue;
                        }
                        ElemTy = ApplyForwardMode(ElemTy);
                    }
                    if (Session.typeTable().requiresTargetLayout(ElemTy) && Layouts.computeLayout(ElemTy, Header.Origin.Source, ParamNode.Span) == nullptr)
                    {
                        SigOk = false;
                    }
                    SemParamDetail PDetail;
                    PDetail.IsAnonymous = true;
                    PDetail.Name = Normal->Name.isIdentifier() ? Normal->Name.identifier() : core::NAME_None;
                    PDetail.IsForward = Normal->IsForward;
                    PDetail.IsPack = true;
                    PDetail.Type = ElemTy;
                    PDetail.TypeSyntax = Normal->Type;
                    PDetail.DefinitionScope = ElemScope;
                    PDetail.Span = ParamNode.Span;
                    CanonicalParams.push_back({ElemTy});
                    Detail.Signature.Params.push_back(std::move(PDetail));
                }
                continue;
            }
            SemParamDetail PDetail;
            PDetail.IsAnonymous = Normal->Name.isDiscard();
            PDetail.Name = Normal->Name.isIdentifier() ? Normal->Name.identifier() : core::NAME_None;
            PDetail.IsForward = Normal->IsForward;
            PDetail.TypeSyntax = Normal->Type;
            PDetail.DefaultAst = Normal->DefaultValue;
            PDetail.DefinitionScope = EffectiveScope;
            PDetail.Span = ParamNode.Span;

            if (IsInterfaceMethod && PDetail.DefaultAst != nullptr)
            {
                const std::string_view IfaceName = OwnerHeader->Name != core::NAME_None ? core::NamePool::instance().text(OwnerHeader->Name) : "<interface>";
                const std::string_view MethodName = Header.Name != core::NAME_None ? core::NamePool::instance().text(Header.Name) : "<method>";
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInterfaceMethodInvalidDecl>(Header.Origin.Source, ParamNode.Span, IfaceName, MethodName, "interface method parameters cannot declare default arguments");
                SigOk = false;
            }
            if (PDetail.IsForward && !FnAst->modifiers().Template)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidForwardParam>(Header.Origin.Source, ParamNode.Span, PDetail.Name != core::NAME_None ? core::NamePool::instance().text(PDetail.Name) : "_");
                SigOk = false;
                continue;
            }
            if (PDetail.Name != core::NAME_None && !Session.nameResolver().validateProtocolName(PDetail.Name, SemDeclKind::Param, Header.Origin.Source, Normal->Name.Span))
            {
                SigOk = false;
            }
            if (!PDetail.IsAnonymous && PDetail.Name != core::NAME_None && !SeenParamNames.insert(PDetail.Name).second)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDeclaration>(Header.Origin.Source, Normal->Name.Span, core::NamePool::instance().text(PDetail.Name));
                SigOk = false;
            }

            PDetail.Type = resolveTypeNode(Normal->Type, EffectiveScope, Header.Hygiene, PDetail.IsForward ? TypePositionKind::ForwardParam : TypePositionKind::ValueParam, InstanceKey, AllowComptimeTypes);
            if (PDetail.Type == Session.typeTable().builtinError())
            {
                SigOk = false;
            }
            else
            {
                if (PDetail.IsForward)
                {
                    if (Session.typeTable().get(PDetail.Type).Kind == hir::SemTypeKind::Reference)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidForwardParam>(Header.Origin.Source, ParamNode.Span, PDetail.Name != core::NAME_None ? core::NamePool::instance().text(PDetail.Name) : "_");
                        SigOk = false;
                    }
                    else
                    {
                        PDetail.Type = ApplyForwardMode(PDetail.Type);
                    }
                }
                if (Session.typeTable().requiresTargetLayout(PDetail.Type) && Layouts.computeLayout(PDetail.Type, Header.Origin.Source, ParamNode.Span) == nullptr)
                {
                    SigOk = false;
                }
                SigOk &= checkParameterDefault(PDetail, Header.Origin.Source, ParamNode.Span);
            }

            hir::SemFuncParam CanParam;
            CanParam.Type = PDetail.Type;
            CanonicalParams.push_back(CanParam);
            Detail.Signature.Params.push_back(std::move(PDetail));
        }

        if (FnAst->ReturnType != nullptr)
        {
            const auto ExprHasTypeof = [](const auto& Self, const ast::Expr* Expr) -> bool
            {
                INK_RETURN_IF(Expr == nullptr, false);
                if (const auto* Call = ast::dynCast<ast::CallExpr>(Expr))
                {
                    if (const auto* Id = ast::dynCast<ast::IdentifierExpr>(Call->Callee); Id != nullptr && core::NamePool::instance().text(Id->Name) == "typeof")
                    {
                        return true;
                    }
                    INK_RETURN_IF(Self(Self, Call->Callee), true);
                    for (const auto& A : Call->Args)
                    {
                        INK_RETURN_IF(Self(Self, A.Value), true);
                    }
                }
                else if (const auto* Paren = ast::dynCast<ast::ParenExpr>(Expr))
                {
                    return Self(Self, Paren->Inner);
                }
                else if (const auto* Sub = ast::dynCast<ast::SubscriptOrGenericExpr>(Expr))
                {
                    INK_RETURN_IF(Self(Self, Sub->Target), true);
                    for (const auto& A : Sub->Args)
                    {
                        INK_RETURN_IF(Self(Self, A.Value), true);
                    }
                }
                return false;
            };
            const auto NeedsReturnParamScope = [&](const auto& Self, const ast::TypeNode* Node) -> bool
            {
                INK_RETURN_IF(Node == nullptr, false);
                switch (Node->getKind())
                {
                case ast::TypeKind::Paren:
                    return ExprHasTypeof(ExprHasTypeof, ast::cast<ast::ParenType>(Node)->Inner);
                case ast::TypeKind::Pointer:
                    return Self(Self, ast::cast<ast::PointerType>(Node)->Inner);
                case ast::TypeKind::Reference:
                    return Self(Self, ast::cast<ast::ReferenceType>(Node)->Inner);
                case ast::TypeKind::Func:
                    {
                        const auto* F = ast::cast<ast::FuncType>(Node);
                        for (const auto& P : F->Params)
                        {
                            INK_RETURN_IF(Self(Self, P.Type), true);
                        }
                        return Self(Self, F->ReturnType);
                    }
                case ast::TypeKind::Named:
                    {
                        for (const auto& Seg : ast::cast<ast::NamedType>(Node)->Segments)
                        {
                            for (const auto& Suf : Seg.Suffixes)
                            {
                                if (const auto* Args = Suf.genericArgs())
                                {
                                    for (const auto& A : *Args)
                                    {
                                        INK_RETURN_IF(ExprHasTypeof(ExprHasTypeof, A.Value), true);
                                    }
                                }
                            }
                        }
                        return false;
                    }
                default:
                    return false;
                }
            };
            ScopeId ReturnScope = EffectiveScope;
            if ((!Detail.Signature.Params.empty() || Detail.Signature.HasReceiver) && NeedsReturnParamScope(NeedsReturnParamScope, FnAst->ReturnType))
            {
                ReturnScope = Session.nameResolver().createScope(EffectiveScope, ModuleId{Header.Def.ModuleIndex}, ScopeKind::FuncParams, Header.Def);
                if (Detail.Signature.HasReceiver)
                {
                    Session.nameResolver().scope(ReturnScope).BoundSelfType = Detail.Signature.CanonicalSig.ReceiverType;
                }
                for (const SemParamDetail& P : Detail.Signature.Params)
                {
                    if (P.IsAnonymous || P.Name == core::NAME_None || !P.Type.valid() || P.Type == Session.typeTable().builtinError())
                    {
                        continue;
                    }
                    SemDeclHeader PHdr;
                    PHdr.OwnerDef = Header.Def;
                    PHdr.LexicalScope = ReturnScope;
                    PHdr.Kind = SemDeclKind::LocalVar;
                    PHdr.Name = P.Name;
                    PHdr.Hygiene = Header.Hygiene;
                    PHdr.IsSynthesized = true;
                    PHdr.Origin.Source = Header.Origin.Source;
                    PHdr.Origin.Span = P.Span;
                    const hir::DefId PDef = Session.allocateDefId(ModuleId{Header.Def.ModuleIndex}, std::move(PHdr));
                    SemVarDetail PVar;
                    PVar.Type = P.Type;
                    PVar.Mutability = frontend::ast::MutabilityKind::Const;
                    PVar.HasInitializer = true;
                    Session.storeVarDetail(PDef, std::move(PVar));
                    ScopeBindingEntry Entry;
                    Entry.Def = PDef;
                    Entry.Hygiene = Header.Hygiene;
                    Entry.IsValueBinding = true;
                    Session.nameResolver().scope(ReturnScope).Symbols[P.Name].push_back(Entry);
                }
            }
            Detail.Signature.CanonicalSig.ReturnType = resolveTypeNode(FnAst->ReturnType, ReturnScope, Header.Hygiene, TypePositionKind::ReturnType, InstanceKey, AllowComptimeTypes);
        }
        else
        {
            Detail.Signature.CanonicalSig.ReturnType = Session.typeTable().builtinVoid();
        }
        // Propagate IsComptimeOnly onto concrete instantiated or comptime-host signatures (ct-only-types).
        if (!Detail.IsComptimeOnly && AllowComptimeTypes)
        {
            auto TypeIsCt = [&](hir::TypeId Ty)
            {
                return Ty.valid() && hir::hasTypeFlag(Session.typeTable().get(Ty).Flags, hir::TypeFlags::IsComptimeOnly);
            };
            if (TypeIsCt(Detail.Signature.CanonicalSig.ReceiverType) || TypeIsCt(Detail.Signature.CanonicalSig.ReturnType))
            {
                Detail.IsComptimeOnly = true;
            }
            for (const auto& P : CanonicalParams)
            {
                if (TypeIsCt(P.Type))
                {
                    Detail.IsComptimeOnly = true;
                    break;
                }
            }
        }

        if (Detail.Signature.CanonicalSig.ReturnType == Session.typeTable().builtinError())
        {
            SigOk = false;
        }
        else if (Coroutine)
        {
            const auto Result = Detail.Signature.CanonicalSig.ReturnType;
            const auto ReturnSpan = FnAst->ReturnType ? FnAst->ReturnType->getSourceRange() : Header.Origin.Span;
            const auto& Types = Session.typeTable();
            const auto* Key = Types.get(Result).InstanceKey;
            const bool Bound = Header.IsGenerator ? Types.isGeneratorInstance(Result, Header.IsAsync ? hir::GeneratorKind::Async : hir::GeneratorKind::Sync) : Types.isTaskInstance(Result);
            if (!Bound || !Key || Key->CanonicalArgs.size() != 1U || !Key->CanonicalArgs.front().isType())
            {
                if (Header.IsGenerator)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidGeneratorType>(Header.Origin.Source, ReturnSpan, formatTypeName(Result), Header.IsAsync ? "expected std.iter.AsyncGenerator[T]" : "expected std.iter.Generator[T]");
                }
                else
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidAsyncReturnType>(Header.Origin.Source, ReturnSpan, formatTypeName(Result));
                }
                return false;
            }
            const auto Item = Key->CanonicalArgs.front().typeArg();
            if (Types.requiresTargetLayout(Item) && !Layouts.computeLayout(Item, Header.Origin.Source, ReturnSpan))
            {
                return false;
            }
            SigOk &= Layouts.computeLayout(Result, Header.Origin.Source, ReturnSpan) != nullptr;
        }
        else if (Session.typeTable().requiresTargetLayout(Detail.Signature.CanonicalSig.ReturnType) && Layouts.computeLayout(Detail.Signature.CanonicalSig.ReturnType, Header.Origin.Source, Header.Origin.Span) == nullptr)
        {
            SigOk = false;
        }

        INK_RETURN_IF(!SigOk, false);
        Detail.Signature.CanonicalSig.Params = CanonicalParams;
        if (Header.IsWrapOriginalImpl)
        {
            Detail.WrapLayerDepth = Session.findWrapLayerDepth(Header.Def);
        }
        Session.storeFunctionDetail(Header.Def, std::move(Detail), InstanceKey);
        return !InstanceKey || VisibilityChecker(Session).checkPublicSignatureConsistency({Header.Def, InstanceKey});
    }

    bool TypeResolver::resolveGlobalDeclType(hir::DefId GlobalDef, const hir::MonomorphKey* InstanceKey, ScopeId OverrideScope)
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(GlobalDef);
        INK_RETURN_IF(Header == nullptr || (Header->IsTemplate && InstanceKey == nullptr) || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField), true);
        const SemVarDetail* Var = Session.findVarDetail(GlobalDef, InstanceKey);
        if (Var == nullptr && InstanceKey != nullptr)
        {
            Var = Session.findVarDetail(GlobalDef, nullptr);
        }
        INK_RETURN_IF(Var == nullptr || Var->TypeSyntax == nullptr, true);
        const ScopeId EffectiveScope = OverrideScope.valid() ? OverrideScope : Header->LexicalScope;
        if (InstanceKey != nullptr)
        {
            const QueryKey Key = QueryKey::makeDecl(QueryKind::GlobalDeclType, GlobalDef, InstanceKey);
            QueryGuard Guard(Session.queryEngine(), Key, Header->Origin.Source, Header->Origin.Span);
            if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
            {
                return true;
            }
            if (Guard.enterResult() != QueryEnterResult::Entered)
            {
                return false;
            }
            const hir::TypeId Resolved = resolveTypeNode(Var->TypeSyntax, EffectiveScope, Header->Hygiene, TypePositionKind::TopLevelOrStaticVar, InstanceKey, Header->IsComptime);
            bool Ok = Resolved != Session.typeTable().builtinError() && (!Session.typeTable().requiresTargetLayout(Resolved) || Layouts.computeLayout(Resolved, Header->Origin.Source, Header->Origin.Span) != nullptr);
            if (Ok)
            {
                SemVarDetail Updated = *Var;
                Updated.Type = Resolved;
                Updated.DefinitionScope = EffectiveScope;
                Session.storeVarDetail(GlobalDef, std::move(Updated), InstanceKey);
            }
            return Guard.finish(Ok ? QueryOutcome::SuccessShareable : QueryOutcome::Failure) == QueryStatus::Completed && Ok;
        }
        const auto Compute = [&]()
        {
            const hir::TypeId Resolved = resolveTypeNode(Var->TypeSyntax, EffectiveScope, Header->Hygiene, TypePositionKind::TopLevelOrStaticVar, nullptr, Header->IsComptime);
            INK_RETURN_IF(Resolved == Session.typeTable().builtinError(), false);
            INK_RETURN_IF(Session.typeTable().requiresTargetLayout(Resolved) && Layouts.computeLayout(Resolved, Header->Origin.Source, Header->Origin.Span) == nullptr, false);
            SemVarDetail Updated = *Var;
            Updated.Type = Resolved;
            Session.storeVarDetail(GlobalDef, std::move(Updated));
            return true;
        };
        return runBoolQuery(Session, QueryKind::GlobalDeclType, *Header, Compute);
    }
} // namespace ink::sema
