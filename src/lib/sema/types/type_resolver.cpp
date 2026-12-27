#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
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
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/qualified_path_util.h"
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

        core::SourceId sourceForScope(SemaSession& Session, ScopeId Scope)
        {
            const auto* Module = Session.getSourceModule(Session.nameResolver().scope(Scope).OwnerModule);
            return Module != nullptr ? Module->sourceId() : core::SourceId{};
        }

        // Alias targets and generic arguments are parsed as expressions. Preserve the
        // entire path so they follow the same rules as an explicit type annotation.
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
        const auto Result = Types.internNominalInstance(Template, *Key, hir::TypeFlags::None);
        const auto Generic = Types.findNominal(Template);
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
                Session.storeNominalInfo(Result, Info);
            }
        }
        return Result;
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

        NamedTarget lookupNamedType(SemaSession& Session, const ast::NamedType& Node, ScopeId Scope, HygieneId RefHygiene);
    } // namespace

    // Node continuations and query transactions share a LIFO stack. Deque growth
    // preserves guard addresses, including when another alias occurs inside a
    // function parameter, return type, pointer, reference or slice.
    struct TypeResolver::Resolution
    {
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
                Frame.Detail.DefinitionScope = Header->LexicalScope;
                const auto* Target = typeSyntaxFromExpr(Session.syntheticAstContext(), Frame.Detail.TargetExprSyntax);
                if (Target == nullptr)
                {
                    // A failed lookup may already have a cached diagnostic.
                    // Only a non-type target needs an alias-specific error here.
                    const std::string Name(core::NamePool::instance().text(Header->Name));
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeAliasNotAType>(Header->Origin.Source, Header->Origin.Span, Name, "<non-type>");
                    return;
                }
                Next = Request{Target, Header->LexicalScope, Header->Hygiene, TypePositionKind::GeneralTypeExpr, Instance, Header->IsComptime};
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
                        const auto Target = lookupNamedType(Session, *ast::cast<ast::NamedType>(Node), Input.Scope, Input.Hygiene);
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
                            if (Frame.Compound->Arguments.empty())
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
                        const auto* Inner = typeSyntaxFromExpr(Session.syntheticAstContext(), Paren.Inner);
                        if (Inner && Paren.Suffixes.empty() && Paren.TailSegments.empty())
                        {
                            Next = Input.child(Inner, TypePositionKind::GeneralTypeExpr);
                        }
                        else if (ast::dynCast<ast::CallExpr>(Paren.Inner) && Paren.Suffixes.empty() && Paren.TailSegments.empty())
                        {
                            // Name resolution and special-form identity belong to the
                            // checker. A call here must produce a compile-time type.
                            const auto Value = Resolver.Services.evaluateConstant(Paren.Inner, Session.typeTable().builtinMetaType(), Input.Scope, Source);
                            if (Value)
                            {
                                Result = Session.constValPool().get(*Value).metaTypeValue();
                            }
                        }
                        else
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidTypeofOperand>(Source, Node->getSourceRange(), "expected a type expression");
                        }
                    }
                    break;
                }
            }

            void requestElement(NodeFrame& Frame)
            {
                const auto& Target = *Frame.Compound;
                const auto* Expr = Target.Arguments[Target.Elements.size()].Value;
                const auto* Element = typeSyntaxFromExpr(Session.syntheticAstContext(), Expr);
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

            void requestFunctionChild(const NodeFrame& Frame, const ast::FuncType& Node)
            {
                const auto Index = Frame.Function->Params.size();
                const bool IsParam = Index < Node.Params.size();
                if (IsParam && Node.Params[Index].IsPackExpansion)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaPackExpansionWithoutPack>(Frame.Source, Node.Params[Index].Span);
                    Result = Error;
                    return;
                }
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
        const auto* Node = typeSyntaxFromExpr(Session.syntheticAstContext(), Expr);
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
        NamedTarget lookupNamedType(SemaSession& Session, const ast::NamedType& Node, ScopeId Scope, HygieneId RefHygiene)
        {
            INK_RETURN_IF(Node.Segments.empty(), Session.typeTable().builtinError());

            const core::SourceId Source = sourceForScope(Session, Scope);

            const auto Unsupported = [&](core::SourceRange Span, std::string_view Description)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Span, Description);
                return Session.typeTable().builtinError();
            };

            const auto& Leaf = Node.Segments.back();
            for (const auto& Segment : Node.Segments)
            {
                INK_RETURN_IF(Segment.name() == nullptr || !Segment.name()->isIdentifier(), Unsupported(Segment.Span, "dynamic name in type path"));
                INK_RETURN_IF(&Segment != &Leaf && !Segment.Suffixes.empty(), Unsupported(Segment.Suffixes.front().Span, "suffix on an intermediate type path segment"));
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
                    INK_RETURN_IF(Arg.IsPackExpansion || !Arg.Value, Unsupported(Arg.Span, "builtin type argument"));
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
                    INK_RETURN_IF(*Ctor == BuiltinTypeConstructor::Array || *Ctor == BuiltinTypeConstructor::Tuple, ResolveConstructor(*Ctor));
                    INK_RETURN_IF(*Ctor == BuiltinTypeConstructor::Slice && Session.wellKnownItems().isBound(WellKnownItemKind::SliceType), ResolveConstructor(BuiltinTypeConstructor::Slice));
                    INK_RETURN_IF(*Ctor == BuiltinTypeConstructor::MutSlice && Session.wellKnownItems().isBound(WellKnownItemKind::MutSliceType), ResolveConstructor(BuiltinTypeConstructor::MutSlice));
                }
                return std::nullopt;
            };

            const auto ResolveDeclTarget = [&](hir::DefId TargetDef) -> std::optional<NamedTarget>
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
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDef);
                INK_RETURN_IF(Header == nullptr, std::nullopt);
                if (Header->Kind == SemDeclKind::TypeAlias)
                {
                    INK_RETURN_IF(!Leaf.Suffixes.empty(), Unsupported(Leaf.Suffixes.front().Span, "type suffix"));
                    return TargetDef;
                }
                if (Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface)
                {
                    INK_RETURN_IF(!Leaf.Suffixes.empty(), Unsupported(Leaf.Suffixes.front().Span, "type suffix"));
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
            if (Node.Segments.size() == 1U)
            {
                const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Scope, LeafName, RefHygiene, UseScope.CurrentOrder));
                INK_RETURN_IF(!Lookup, Session.typeTable().builtinError());
                if (Lookup->Kind == LookupOutcomeKind::SelfType)
                {
                    INK_RETURN_IF(!Leaf.Suffixes.empty(), Unsupported(Leaf.Suffixes.front().Span, "type suffix"));
                    return Lookup->SelfType;
                }
                if ((Lookup->Kind == LookupOutcomeKind::Decls || Lookup->Kind == LookupOutcomeKind::AmbiguousModuleAndSymbol) && !Lookup->Decls.empty())
                {
                    if (const auto Resolved = ResolveDeclTarget(Lookup->Decls.front()); Resolved.has_value())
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
            INK_RETURN_IF(diagnoseQualifiedLookupFailure(Session, *Qual, SegNames, Source, Node.getSourceRange(), SegSpans), Session.typeTable().builtinError());
            if (Qual->Kind == LookupOutcomeKind::Decls && !Qual->Decls.empty())
            {
                if (const auto Resolved = ResolveDeclTarget(Qual->Decls.front()); Resolved.has_value())
                {
                    return *Resolved;
                }
            }
            else if (Qual->Kind == LookupOutcomeKind::NotFound && Qual->TargetModule.has_value())
            {
                if (const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath); BuiltinMod.has_value() && *Qual->TargetModule == *BuiltinMod)
                {
                    if (const auto Builtin = ResolveBuiltinPrimitiveOrNamed(); Builtin.has_value())
                    {
                        return *Builtin;
                    }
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

    bool TypeResolver::resolveFuncSignature(hir::DefId FuncDef)
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(FuncDef);
        INK_RETURN_IF(Header == nullptr || Header->IsTemplate || Header->AstDecl == nullptr || Header->AstDecl->getKind() != frontend::ast::DeclKind::Func, true);
        const auto Compute = [&]()
        {
            return computeFuncSignature(*Header);
        };
        return runBoolQuery(Session, QueryKind::DeclSignature, *Header, Compute);
    }

    bool TypeResolver::computeFuncSignature(const SemDeclHeader& Header)
    {
        const auto* FnAst = frontend::ast::cast<frontend::ast::FuncDecl>(Header.AstDecl);
        const bool Coroutine = Header.IsAsync || Header.IsGenerator;
        if (Coroutine && (Header.IsComptime || !FnAst->Body || (Header.Kind != SemDeclKind::Function && Header.Kind != SemDeclKind::Method)))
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

        SemFunctionDetail Detail;
        Detail.HasBody = FnAst->Body != nullptr;
        Detail.IsComptimeOnly = Header.IsComptime;
        const auto* Attrs = readDeclarationAttributes(Header);
        // Continue checking independent parameter and return type errors.
        bool SigOk = Attrs != nullptr || !Header.requiresAttributeDecode();
        Detail.IsNoReturn = Attrs != nullptr && Attrs->IsNoReturn;
        Detail.Signature.CanonicalSig.Abi = Attrs != nullptr && Attrs->HasExplicitAbi ? Attrs->ExplicitAbi : hir::AbiKind::Ink;
        Detail.Signature.CanonicalSig.IsCVariadic = FnAst->Params.HasCVariadic;

        Detail.Signature.ReturnTypeSyntax = FnAst->ReturnType;
        if (FnAst->Receiver)
        {
            const auto Owner = Session.typeTable().findNominal(Header.OwnerDef);
            INK_RETURN_IF(!Owner, false);
            const auto Modifier = FnAst->Receiver->Modifier;
            auto& Sig = Detail.Signature;
            Sig.HasReceiver = true;
            Sig.ReceiverIsMutRef = Modifier == ast::RefModifierKind::Ref;
            Sig.ReceiverIsConstRef = Modifier == ast::RefModifierKind::ConstRef;
            Sig.ReceiverIsByValue = Modifier == ast::RefModifierKind::None;
            Sig.CanonicalSig.ReceiverType = Sig.ReceiverIsByValue ? *Owner : Session.typeTable().internReference(*Owner, Sig.ReceiverIsConstRef ? hir::Qualifier::Const : hir::Qualifier::Mut);
        }

        std::vector<hir::SemFuncParam> CanonicalParams;
        std::unordered_set<core::Name> SeenParamNames;
        for (const frontend::ast::Param& ParamNode : FnAst->Params.Params)
        {
            const frontend::ast::NormalParam* Normal = ParamNode.normal();
            if (Normal == nullptr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Header.Origin.Source, ParamNode.Span, "parameter splice");
                SigOk = false;
                continue;
            }
            if (Normal->IsPack)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaPackExpansionWithoutPack>(Header.Origin.Source, ParamNode.Span);
                SigOk = false;
                continue;
            }
            SemParamDetail PDetail;
            PDetail.IsAnonymous = Normal->Name.isDiscard();
            PDetail.Name = Normal->Name.isIdentifier() ? Normal->Name.identifier() : core::NAME_None;
            PDetail.IsForward = Normal->IsForward;
            PDetail.TypeSyntax = Normal->Type;
            PDetail.DefaultAst = Normal->DefaultValue;
            PDetail.DefinitionScope = Header.LexicalScope;
            PDetail.Span = ParamNode.Span;

            if (PDetail.IsForward && !FnAst->modifiers().Template)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidForwardParam>(Header.Origin.Source, ParamNode.Span, PDetail.Name != core::NAME_None ? core::NamePool::instance().text(PDetail.Name) : "_");
                SigOk = false;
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

            PDetail.Type = resolveTypeNode(Normal->Type, Header.LexicalScope, Header.Hygiene, TypePositionKind::ValueParam, nullptr, Header.IsComptime);
            if (PDetail.Type == Session.typeTable().builtinError())
            {
                SigOk = false;
            }
            else
            {
                if (Session.typeTable().requiresTargetLayout(PDetail.Type) && Layouts.computeLayout(PDetail.Type, Header.Origin.Source, ParamNode.Span) == nullptr)
                {
                    SigOk = false;
                }
                const hir::SemType& PTypeInfo = Session.typeTable().get(PDetail.Type);
                if (PTypeInfo.Kind == hir::SemTypeKind::Reference && !PTypeInfo.IsConstQual && PDetail.DefaultAst != nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMutRefParamDefaultForbidden>(Header.Origin.Source, ParamNode.Span, PDetail.Name != core::NAME_None ? core::NamePool::instance().text(PDetail.Name) : "_");
                    SigOk = false;
                }
            }

            hir::SemFuncParam CanParam;
            CanParam.Type = PDetail.Type;
            CanonicalParams.push_back(CanParam);
            Detail.Signature.Params.push_back(std::move(PDetail));
        }

        if (FnAst->ReturnType != nullptr)
        {
            Detail.Signature.CanonicalSig.ReturnType = resolveTypeNode(FnAst->ReturnType, Header.LexicalScope, Header.Hygiene, TypePositionKind::ReturnType, nullptr, Header.IsComptime);
        }
        else
        {
            Detail.Signature.CanonicalSig.ReturnType = Session.typeTable().builtinVoid();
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
        Session.storeFunctionDetail(Header.Def, std::move(Detail));
        return true;
    }

    bool TypeResolver::resolveGlobalDeclType(hir::DefId GlobalDef)
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(GlobalDef);
        INK_RETURN_IF(Header == nullptr || Header->IsTemplate || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField), true);
        const SemVarDetail* Var = Session.findVarDetail(GlobalDef);
        INK_RETURN_IF(Var == nullptr || Var->TypeSyntax == nullptr, true);
        const auto Compute = [&]()
        {
            const hir::TypeId Resolved = resolveTypeNode(Var->TypeSyntax, Header->LexicalScope, Header->Hygiene, TypePositionKind::TopLevelOrStaticVar, nullptr, Header->IsComptime);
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
