#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/qualified_path_util.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"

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
                    if (Args->IsOptional || Args->Target == nullptr)
                    {
                        return nullptr;
                    }
                    Suffixes.push_back({Args->Args, {Args->Target->getSourceRange().getEnd(), Args->getSourceRange().getEnd()}});
                    Cursor = Args->Target;
                }
                std::reverse(Suffixes.begin(), Suffixes.end());
                if (const auto* Member = ast::dynCast<ast::MemberAccessExpr>(Cursor))
                {
                    if (Member->AccessKind != ast::MemberAccessKind::Dot)
                    {
                        return nullptr;
                    }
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
                if (Inner == nullptr)
                {
                    return nullptr;
                }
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

    TypeResolver::TypeResolver(SemaSession& Session, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder, FfiValidator& Ffi, LayoutCalculator& Layouts)
        : Session(Session),
          AttrResolver(AttrResolver),
          AttrDecoder(AttrDecoder),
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
        if (!Type.valid() || Type == Session.typeTable().builtinError())
        {
            return false;
        }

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

    // A lookup can finish immediately or request an alias or a slice element.
    // In particular, qualified aliases take the very same path as local ones.
    namespace
    {
        struct SliceTarget
        {
                const ast::Expr* Element;
                hir::Qualifier Qualifier;
        };

        using NamedTarget = std::variant<hir::TypeId, hir::DefId, SliceTarget>;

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
                    std::optional<hir::Qualifier> Slice;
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
                if (Header == nullptr || Header->AstDecl == nullptr || Header->AstDecl->getKind() != ast::DeclKind::TypeAlias)
                {
                    return;
                }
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
                            const auto& Slice = std::get<SliceTarget>(Target);
                            Frame.Slice = Slice.Qualifier;
                            const auto* Element = typeSyntaxFromExpr(Session.syntheticAstContext(), Slice.Element);
                            if (Element == nullptr)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Slice.Element->getSourceRange(), "non-type expression in " + std::string(typePositionContextName(TypePositionKind::ArrayOrSliceElement)));
                                return;
                            }
                            Next = Input.child(Element, TypePositionKind::ArrayOrSliceElement);
                        }
                        break;
                    }
                case ast::TypeKind::Func:
                    beginFunction(Frame, *ast::cast<ast::FuncType>(Node));
                    break;
                case ast::TypeKind::Paren:
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidTypeofOperand>(Source, Node->getSourceRange(), "dependent or parenthesized type expressions are not yet supported in Phase 1");
                    break;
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
                else if (Frame.Slice)
                {
                    Result = Session.typeTable().internSlice(Result, *Frame.Slice);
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
                hir::AbiKind Abi = hir::AbiKind::Ink;
                bool HasExplicitAbi = false;
                std::uint64_t Mask = 0U;
                if (!Node.Attributes.empty())
                {
                    SyntaxMountTarget Mount;
                    const auto Attrs = Resolver.AttrResolver.evalSyntaxNodeAttributes(Mount, Frame.Input.Scope, Node.Attributes, MetaTargetBit::FuncType, AttributeScope::TopLevel, false);
                    Mask = Resolver.AttrResolver.collectAllowLintMask(Attrs);
                    if (!Resolver.AttrDecoder.decodeForFuncType(Attrs, Node.Spelling == ast::FuncTypeSpelling::FuncPtr, Abi, HasExplicitAbi, Frame.Source, Node.getSourceRange()))
                    {
                        return;
                    }
                }

                Frame.Function.emplace(Session.lintScopes(), Mask, Abi);
                if (Node.HasCVariadic && Node.Spelling == ast::FuncTypeSpelling::FuncPtr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedCVariadic>(Frame.Source, Node.VariadicSpan, hir::describeAbi(Abi).DisplayName);
                    return;
                }
                Frame.Function->Params.reserve(Node.Params.size());
                requestFunctionChild(Frame, Node);
            }

            void requestFunctionChild(const NodeFrame& Frame, const ast::FuncType& Node)
            {
                const auto Index = Frame.Function->Params.size();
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
                if (!Resolver.Ffi.checkExternalFuncSignature({}, Sig, Frame.Source, UnsupportedVariadic ? Node.VariadicSpan : Node.getSourceRange()))
                {
                    return Error;
                }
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
            if (Node.Segments.empty())
            {
                return Session.typeTable().builtinError();
            }

            const core::SourceId Source = sourceForScope(Session, Scope);

            const auto Unsupported = [&](core::SourceRange Span, std::string_view Description)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Span, Description);
                return Session.typeTable().builtinError();
            };

            const auto& Leaf = Node.Segments.back();
            for (const auto& Segment : Node.Segments)
            {
                if (Segment.name() == nullptr || !Segment.name()->isIdentifier())
                {
                    return Unsupported(Segment.Span, "dynamic name in type path");
                }
                if (&Segment != &Leaf && !Segment.Suffixes.empty())
                {
                    return Unsupported(Segment.Suffixes.front().Span, "suffix on an intermediate type path segment");
                }
            }

            const auto& Names = core::NamePool::instance();
            const auto LeafName = Leaf.name()->identifier();
            const auto LeafText = Names.text(LeafName);

            const auto ResolveSliceConstructor = [&](bool IsMutable) -> NamedTarget
            {
                if (Leaf.Suffixes.empty())
                {
                    return Unsupported(Leaf.Span, "builtin slice type requires a single element type argument");
                }
                const auto& Suffix = Leaf.Suffixes.front();
                const auto* Args = Suffix.genericArgs();
                if (Args == nullptr)
                {
                    return Unsupported(Suffix.Span, "type suffix");
                }
                if (Leaf.Suffixes.size() > 1U)
                {
                    return Unsupported(Leaf.Suffixes[1].Span, "additional suffix on a builtin type constructor");
                }
                for (const auto& Arg : *Args)
                {
                    if (Arg.Label.has_value())
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaNamedArgOnBuiltinType>(Source, Arg.Span, LeafText);
                        return Session.typeTable().builtinError();
                    }
                }
                if (Args->size() != 1U || Args->front().IsPackExpansion || Args->front().Value == nullptr)
                {
                    return Unsupported(Suffix.Span, "builtin type argument list");
                }
                return SliceTarget{Args->front().Value, IsMutable ? hir::Qualifier::Mut : hir::Qualifier::Const};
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
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Node.getSourceRange(), "std.builtin.string");
                            return Types.builtinError();
                        }
                    }
                    if (!Leaf.Suffixes.empty())
                    {
                        return Unsupported(Leaf.Suffixes.front().Span, "type suffix");
                    }
                    return Builtin;
                }
                if (const auto Ctor = builtinConstructor(LeafText); Ctor.has_value())
                {
                    if (*Ctor == BuiltinTypeConstructor::Slice && Session.wellKnownItems().isBound(WellKnownItemKind::SliceType))
                    {
                        return ResolveSliceConstructor(false);
                    }
                    if (*Ctor == BuiltinTypeConstructor::MutSlice && Session.wellKnownItems().isBound(WellKnownItemKind::MutSliceType))
                    {
                        return ResolveSliceConstructor(true);
                    }
                }
                return std::nullopt;
            };

            const auto ResolveDeclTarget = [&](hir::DefId TargetDef) -> std::optional<NamedTarget>
            {
                if (const auto WellKnown = Session.wellKnownItems().identify(TargetDef); WellKnown.has_value())
                {
                    if (*WellKnown == WellKnownItemKind::SliceType)
                    {
                        return ResolveSliceConstructor(false);
                    }
                    if (*WellKnown == WellKnownItemKind::MutSliceType)
                    {
                        return ResolveSliceConstructor(true);
                    }
                    if (*WellKnown == WellKnownItemKind::StringType)
                    {
                        if (!Leaf.Suffixes.empty())
                        {
                            return Unsupported(Leaf.Suffixes.front().Span, "type suffix");
                        }
                        return Session.typeTable().builtinString();
                    }
                }
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDef);
                if (Header == nullptr)
                {
                    return std::nullopt;
                }
                if (Header->Kind == SemDeclKind::TypeAlias)
                {
                    if (!Leaf.Suffixes.empty())
                    {
                        return Unsupported(Leaf.Suffixes.front().Span, "type suffix");
                    }
                    return TargetDef;
                }
                if (Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface)
                {
                    if (!Leaf.Suffixes.empty())
                    {
                        return Unsupported(Leaf.Suffixes.front().Span, "type suffix");
                    }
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
                if (!Lookup)
                {
                    return Session.typeTable().builtinError();
                }
                if (Lookup->Kind == LookupOutcomeKind::SelfType)
                {
                    if (!Leaf.Suffixes.empty())
                    {
                        return Unsupported(Leaf.Suffixes.front().Span, "type suffix");
                    }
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
            if (!Qual)
            {
                return Session.typeTable().builtinError();
            }
            if (diagnoseQualifiedLookupFailure(Session, *Qual, SegNames, Source, Node.getSourceRange(), SegSpans))
            {
                return Session.typeTable().builtinError();
            }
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
        // A subgraph invalidation retains evaluated syntax. Rebuild the summary
        // through its producer without retrying a failed attribute evaluation.
        const auto Key = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, Header.Def);
        if (Header.requiresAttributeDecode() && Session.queryEngine().statusOf(Key) == QueryStatus::NotStarted && Session.findDecodedHeaderAttrs(Header.Def) == nullptr)
        {
            DeclAttrSummary Summary;
            return AttrDecoder.decodePreSignatureForDecl(Header.Def, nullptr, Header.AppliedAttrs, Summary) ? Session.findDecodedHeaderAttrs(Header.Def) : nullptr;
        }
        return Session.readDecodedHeaderAttrs(Header.Def, Header.Origin.Source, Header.Origin.Span);
    }

    bool TypeResolver::resolveFuncSignature(hir::DefId FuncDef)
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(FuncDef);
        if (Header == nullptr || Header->IsTemplate || Header->Kind != SemDeclKind::Function || Header->AstDecl == nullptr || Header->AstDecl->getKind() != frontend::ast::DeclKind::Func)
        {
            return true;
        }
        const auto* FnAst = frontend::ast::cast<frontend::ast::FuncDecl>(Header->AstDecl);
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::DeclSignature, FuncDef, nullptr);
        QueryGuard Guard(Session.queryEngine(), QKey, Header->Origin.Source, Header->Origin.Span);
        if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
        {
            return true;
        }
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return false;
        }

        const LintSnapshotGuard LintGuard(Session.lintScopes(), Header->InheritedAllowLintMask);

        if (Header->IsAsync || Header->IsGenerator)
        {
            if (Header->IsGenerator)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidGeneratorDeclaration>(Header->Origin.Source, FnAst->modifiers().GeneratorSpan, "generator signatures require a generator type");
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidAsyncDeclaration>(Header->Origin.Source, FnAst->modifiers().AsyncSpan, "async signatures require a task type");
            }
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }

        SemFunctionDetail Detail;
        Detail.HasBody = FnAst->Body != nullptr;
        Detail.IsComptimeOnly = Header->IsComptime;
        const auto* Attrs = readDeclarationAttributes(*Header);
        // Continue checking independent parameter and return type errors.
        bool SigOk = Attrs != nullptr || !Header->requiresAttributeDecode();
        Detail.IsNoReturn = Attrs != nullptr && Attrs->IsNoReturn;
        Detail.Signature.CanonicalSig.Abi = Attrs != nullptr && Attrs->HasExplicitAbi ? Attrs->ExplicitAbi : hir::AbiKind::Ink;
        Detail.Signature.CanonicalSig.IsCVariadic = FnAst->Params.HasCVariadic;
        Detail.IsExternAbi = Detail.Signature.CanonicalSig.Abi != hir::AbiKind::Ink;

        std::vector<hir::SemFuncParam> CanonicalParams;
        std::unordered_set<core::Name> SeenParamNames;
        for (const frontend::ast::Param& ParamNode : FnAst->Params.Params)
        {
            const frontend::ast::NormalParam* Normal = ParamNode.normal();
            if (Normal == nullptr)
            {
                continue;
            }
            SemParamDetail PDetail;
            PDetail.IsAnonymous = Normal->Name.isDiscard();
            PDetail.Name = Normal->Name.isIdentifier() ? Normal->Name.identifier() : core::NAME_None;
            PDetail.IsForward = Normal->IsForward;
            PDetail.IsPack = Normal->IsPack;
            PDetail.HasDefaultExpr = Normal->DefaultValue != nullptr;
            PDetail.TypeSyntax = Normal->Type;
            PDetail.DefaultAst = Normal->DefaultValue;
            PDetail.DefinitionScope = Header->LexicalScope;
            PDetail.Span = ParamNode.Span;

            if (PDetail.IsForward && !FnAst->modifiers().Template)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidForwardParam>(Header->Origin.Source, ParamNode.Span, PDetail.Name != core::NAME_None ? core::NamePool::instance().text(PDetail.Name) : "_");
                SigOk = false;
            }
            if (PDetail.Name != core::NAME_None && !Session.nameResolver().validateProtocolName(PDetail.Name, SemDeclKind::Param, Header->Origin.Source, Normal->Name.Span))
            {
                SigOk = false;
            }
            if (!PDetail.IsAnonymous && PDetail.Name != core::NAME_None && !SeenParamNames.insert(PDetail.Name).second)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDeclaration>(Header->Origin.Source, Normal->Name.Span, core::NamePool::instance().text(PDetail.Name));
                SigOk = false;
            }

            PDetail.Type = resolveTypeNode(Normal->Type, Header->LexicalScope, Header->Hygiene, TypePositionKind::ValueParam, nullptr, Header->IsComptime);
            if (PDetail.Type == Session.typeTable().builtinError())
            {
                SigOk = false;
            }
            else
            {
                if (Session.typeTable().requiresTargetLayout(PDetail.Type) && Layouts.computeLayout(PDetail.Type, Header->Origin.Source, ParamNode.Span) == nullptr)
                {
                    SigOk = false;
                }
                const hir::SemType& PTypeInfo = Session.typeTable().get(PDetail.Type);
                if (PTypeInfo.Kind == hir::SemTypeKind::Reference && !PTypeInfo.IsConstQual && PDetail.HasDefaultExpr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMutRefParamDefaultForbidden>(Header->Origin.Source, ParamNode.Span, PDetail.Name != core::NAME_None ? core::NamePool::instance().text(PDetail.Name) : "_");
                    SigOk = false;
                }
            }

            hir::SemFuncParam CanParam;
            CanParam.Type = PDetail.Type;
            CanonicalParams.push_back(CanParam);
            Detail.Signature.Params.push_back(std::move(PDetail));
        }

        Detail.Signature.CanonicalSig.Params = Session.hirArena().copySlice<hir::SemFuncParam>(CanonicalParams);
        if (FnAst->ReturnType != nullptr)
        {
            Detail.Signature.CanonicalSig.ReturnType = resolveTypeNode(FnAst->ReturnType, Header->LexicalScope, Header->Hygiene, TypePositionKind::ReturnType, nullptr, Header->IsComptime);
        }
        else
        {
            Detail.Signature.CanonicalSig.ReturnType = Session.typeTable().builtinVoid();
        }

        if (Detail.Signature.CanonicalSig.ReturnType == Session.typeTable().builtinError())
        {
            SigOk = false;
        }
        else if (Session.typeTable().requiresTargetLayout(Detail.Signature.CanonicalSig.ReturnType) && Layouts.computeLayout(Detail.Signature.CanonicalSig.ReturnType, Header->Origin.Source, Header->Origin.Span) == nullptr)
        {
            SigOk = false;
        }

        if (!SigOk)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }
        Session.storeFunctionDetail(FuncDef, std::move(Detail));
        return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
    }

    bool TypeResolver::resolveGlobalDeclType(hir::DefId GlobalDef)
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(GlobalDef);
        if (Header == nullptr || Header->IsTemplate || Header->Kind != SemDeclKind::GlobalVar)
        {
            return true;
        }
        const SemVarDetail* Var = Session.findVarDetail(GlobalDef);
        if (Var == nullptr || Var->TypeSyntax == nullptr)
        {
            return true;
        }
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::GlobalDeclType, GlobalDef, nullptr);
        QueryGuard Guard(Session.queryEngine(), QKey, Header->Origin.Source, Header->Origin.Span);
        if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
        {
            return true;
        }
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return false;
        }

        const LintSnapshotGuard LintGuard(Session.lintScopes(), Header->InheritedAllowLintMask);
        const hir::TypeId Resolved = resolveTypeNode(Var->TypeSyntax, Header->LexicalScope, Header->Hygiene, TypePositionKind::TopLevelOrStaticVar, nullptr, Header->IsComptime);
        if (Resolved == Session.typeTable().builtinError())
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }
        if (Session.typeTable().requiresTargetLayout(Resolved) && Layouts.computeLayout(Resolved, Header->Origin.Source, Header->Origin.Span) == nullptr)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }
        SemVarDetail Updated = *Var;
        Updated.Type = Resolved;
        Session.storeVarDetail(GlobalDef, std::move(Updated));
        return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
    }
} // namespace ink::sema
