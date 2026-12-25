#include "../resolve/builtin_names.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <array>
#include <limits>
#include <string>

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

        hir::TypeId tryResolveBuiltinTypeName(std::string_view Name, SemaSession& Session, core::SourceId Source, core::SourceRange Span)
        {
            auto& Types = Session.typeTable();
            const auto Id = Types.lookupBuiltin(Name);
            if (Id == Types.builtinString() && !Session.wellKnownItems().isBound(WellKnownItemKind::StringType))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Span, {}, std::string("std.builtin.string")));
                return Types.builtinError();
            }
            return Id;
        }

        hir::TypeId stripRefForOverload(hir::TypeId Type, const hir::TypeTable& Types) noexcept
        {
            if (!Type.valid())
            {
                return Type;
            }
            const hir::SemType& Info = Types.get(Type);
            if (Info.Kind == hir::SemTypeKind::Reference)
            {
                return Info.ElementType;
            }
            return Type;
        }
    } // namespace

    TypeResolver::TypeResolver(SemaSession& Session, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder, FfiValidator& Ffi)
        : Session(Session),
          AttrResolver(AttrResolver),
          AttrDecoder(AttrDecoder),
          Ffi(Ffi)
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
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidVoidTypePosition>(Source, Span, {}, ContextName));
                return false;
            }
        }

        if (Info.Kind == hir::SemTypeKind::Reference)
        {
            const bool Allowed = Position == TypePositionKind::GeneralTypeExpr || Position == TypePositionKind::LocalConst || Position == TypePositionKind::ForInBinding || Position == TypePositionKind::StructOrClassConstField || Position == TypePositionKind::ValueParam || Position == TypePositionKind::ReturnType || Position == TypePositionKind::TupleElement;
            if (!Allowed)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidReferenceTypePosition>(Source, Span, {}, formatTypeName(Type), ContextName));
                return false;
            }
        }

        if (hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsOpaqueFfi))
        {
            const bool Allowed = Position == TypePositionKind::GeneralTypeExpr || Position == TypePositionKind::PointerPointee || Position == TypePositionKind::ExtendTarget;
            if (!Allowed)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaOpaqueTypeByValue>(Source, Span, {}, formatTypeName(Type), ContextName));
                return false;
            }
        }

        if (!InsideComptimeContext && hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsComptimeOnly))
        {
            const bool Allowed = Position == TypePositionKind::GeneralTypeExpr;
            if (!Allowed)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeOnlyTypeInRuntime>(Source, Span, {}, formatTypeName(Type), ContextName));
                return false;
            }
        }

        return true;
    }

    hir::TypeId TypeResolver::resolveTypeNode(const frontend::ast::TypeNode* Node, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst)
    {
        if (Node == nullptr)
        {
            return Session.typeTable().builtinError();
        }

        const core::SourceId Source = sourceForScope(Session, Scope);

        hir::TypeId Resolved = Session.typeTable().builtinError();
        switch (Node->getKind())
        {
        case frontend::ast::TypeKind::Error:
            return Session.typeTable().builtinError();
        case frontend::ast::TypeKind::Pointer:
            {
                const auto* PtrNode = frontend::ast::cast<frontend::ast::PointerType>(Node);
                const hir::TypeId Pointee = resolveTypeNode(PtrNode->Inner, Scope, RefHygiene, TypePositionKind::PointerPointee, ActiveSubst);
                if (Pointee == Session.typeTable().builtinError())
                {
                    return Pointee;
                }
                Resolved = Session.typeTable().internPointer(Pointee, PtrNode->IsConst);
                break;
            }
        case frontend::ast::TypeKind::Reference:
            {
                const auto* RefNode = frontend::ast::cast<frontend::ast::ReferenceType>(Node);
                const hir::TypeId Referent = resolveTypeNode(RefNode->Inner, Scope, RefHygiene, TypePositionKind::ReferenceReferent, ActiveSubst);
                if (Referent == Session.typeTable().builtinError())
                {
                    return Referent;
                }
                Resolved = Session.typeTable().internReference(Referent, RefNode->IsConst);
                break;
            }
        case frontend::ast::TypeKind::Named:
            Resolved = resolveNamedType(*frontend::ast::cast<frontend::ast::NamedType>(Node), Scope, RefHygiene, ActiveSubst);
            break;
        case frontend::ast::TypeKind::Func:
            Resolved = resolveFuncType(*frontend::ast::cast<frontend::ast::FuncType>(Node), Scope, RefHygiene, ActiveSubst);
            break;
        case frontend::ast::TypeKind::Paren:
            Resolved = resolveParenType(*frontend::ast::cast<frontend::ast::ParenType>(Node), Scope, RefHygiene, ActiveSubst);
            break;
        }

        if (Resolved != Session.typeTable().builtinError())
        {
            if (!validateTypeForPosition(Resolved, Position, false, Source, Node->getSourceRange()))
            {
                return Session.typeTable().builtinError();
            }
        }
        return Resolved;
    }

    hir::TypeId TypeResolver::resolveTypeExpr(const frontend::ast::Expr* Expr, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst)
    {
        const auto* Node = typeSyntaxFromExpr(Session.syntheticAstContext(), Expr);
        if (Node == nullptr && Expr != nullptr)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedSyntax>(sourceForScope(Session, Scope), Expr->getSourceRange(), {}, "non-type expression in " + std::string(typePositionContextName(Position))));
        }
        return resolveTypeNode(Node, Scope, RefHygiene, Position, ActiveSubst);
    }

    hir::TypeId TypeResolver::resolveTypeAlias(hir::DefId AliasDef, const hir::MonomorphKey* InstanceKey, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        const QueryKey Key = QueryKey::makeDecl(QueryKind::TypeAliasExpand, AliasDef, InstanceKey);
        QueryGuard Guard(Session.queryEngine(), Key, UseSource, UseSpan);
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
            {
                if (const auto Detail = Session.getTypeAliasDetail(AliasDef, InstanceKey); Detail.has_value() && *Detail != nullptr && (*Detail)->ResolvedTargetType.valid())
                {
                    return (*Detail)->ResolvedTargetType;
                }
            }
            return Session.typeTable().builtinError();
        }

        const SemDeclHeader* Header = Session.findLoadedDeclHeader(AliasDef);
        if (Header == nullptr || Header->AstDecl == nullptr || Header->AstDecl->getKind() != frontend::ast::DeclKind::TypeAlias)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return Session.typeTable().builtinError();
        }

        const auto* AliasAst = frontend::ast::cast<frontend::ast::TypeAliasDecl>(Header->AstDecl);
        const frontend::ast::Expr* TargetExpr = AliasAst->AliasedExpr;
        const auto* Target = typeSyntaxFromExpr(Session.syntheticAstContext(), TargetExpr);
        const auto Resolved = resolveTypeNode(Target, Header->LexicalScope, Header->Hygiene, TypePositionKind::GeneralTypeExpr, InstanceKey);
        if (Resolved == Session.typeTable().builtinError())
        {
            // A failed lookup can reuse an earlier diagnostic from the query cache.
            // Only a target that is not type syntax needs an alias-specific error.
            if (Target == nullptr)
            {
                const std::string AliasName(core::NamePool::instance().text(Header->Name));
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaTypeAliasNotAType>(Header->Origin.Source, Header->Origin.Span, {}, AliasName, "<non-type>"));
            }
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return Session.typeTable().builtinError();
        }

        SemTypeAliasDetail Detail;
        Detail.ResolvedTargetType = Resolved;
        Detail.TargetExprSyntax = TargetExpr;
        Detail.DefinitionScope = Header->LexicalScope;
        if (Guard.finish(QueryOutcome::Success) != QueryStatus::Completed)
        {
            return Session.typeTable().builtinError();
        }
        Session.storeTypeAliasDetail(AliasDef, Detail, InstanceKey);
        return Resolved;
    }

    hir::TypeId TypeResolver::resolveNamedType(const frontend::ast::NamedType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst)
    {
        if (Node.Segments.empty())
        {
            return Session.typeTable().builtinError();
        }

        const core::SourceId Source = sourceForScope(Session, Scope);

        const auto Unsupported = [&](core::SourceRange Span, std::string_view Description)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Span, {}, std::string(Description)));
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
        const auto FirstName = Node.Segments.front().name()->identifier();
        const bool Unqualified = Node.Segments.size() == 1U;
        const bool BuiltinPath = isBuiltinTypePath(Node.Segments);
        const auto LeafText = Names.text(Leaf.name()->identifier());
        if (!Leaf.Suffixes.empty())
        {
            const auto& Suffix = Leaf.Suffixes.front();
            const auto* Args = Suffix.genericArgs();
            const auto Constructor = builtinConstructor(LeafText);
            if (!BuiltinPath || !Constructor || Args == nullptr)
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
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaNamedArgOnBuiltinType>(Source, Arg.Span, {}, std::string(LeafText)));
                    return Session.typeTable().builtinError();
                }
            }
            const bool IsMutable = *Constructor == BuiltinTypeConstructor::MutSlice;
            const bool IsSlice = IsMutable || *Constructor == BuiltinTypeConstructor::Slice;
            if (!IsSlice || Args->size() != 1U || Args->front().IsPackExpansion || Args->front().Value == nullptr)
            {
                return Unsupported(Suffix.Span, "builtin type argument list");
            }
            const auto Element = resolveTypeExpr(Args->front().Value, Scope, RefHygiene, TypePositionKind::ArrayOrSliceElement, ActiveSubst);
            return Element == Session.typeTable().builtinError() ? Element : Session.typeTable().internSlice(Element, IsMutable);
        }

        if (BuiltinPath)
        {
            const auto Builtin = tryResolveBuiltinTypeName(LeafText, Session, Source, Node.getSourceRange());
            if (Builtin.valid())
            {
                return Builtin;
            }
        }

        const auto& UseScope = Session.nameResolver().scope(Scope);
        const auto Lookup = Session.nameResolver().lookupUnqualified(Scope, FirstName, RefHygiene, UseScope.CurrentOrder);
        if (!Lookup.has_value())
        {
            Session.recordModuleLoadFailure(Lookup.error());
            return Session.typeTable().builtinError();
        }

        hir::DefId TargetDef;
        const auto* Missing = &Node.Segments.front();
        if (Unqualified && Lookup->Kind == LookupOutcomeKind::SelfType)
        {
            return Lookup->SelfType;
        }
        if (Unqualified && Lookup->Kind == LookupOutcomeKind::Decls && !Lookup->Decls.empty())
        {
            TargetDef = Lookup->Decls.front();
        }
        else if (Lookup->Kind == LookupOutcomeKind::ModuleNamespace && Lookup->ModuleNode != nullptr)
        {
            const NamespaceTreeNode* Cursor = Lookup->ModuleNode;
            for (const auto& Segment : Node.Segments.subspan(1U))
            {
                Missing = &Segment;
                const auto Name = Segment.name()->identifier();
                const auto Child = Cursor->Children.find(Name);
                if (Child != Cursor->Children.end())
                {
                    Cursor = Child->second.get();
                    continue;
                }
                if (!Cursor->BoundModule.has_value() || &Segment != &Leaf)
                {
                    break;
                }
                VisibilityAccessContext Access;
                Access.FromModule = UseScope.OwnerModule;
                const auto Qual = Session.nameResolver().lookupQualifiedInModule(*Cursor->BoundModule, Name, Access, Source, Segment.Span);
                if (!Qual.has_value())
                {
                    Session.recordModuleLoadFailure(Qual.error());
                    return Session.typeTable().builtinError();
                }
                if (Qual->WasPrivate)
                {
                    const ModuleInterface* TargetMod = Session.getModule(*Cursor->BoundModule);
                    const std::string TargetModName = TargetMod != nullptr ? std::string(TargetMod->canonicalPath()) : std::string{};
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaPrivateAccessViolation>(Source, Segment.Span, {}, std::string(Names.text(Name)), TargetModName));
                    return Session.typeTable().builtinError();
                }
                if (Qual->Kind == LookupOutcomeKind::Decls && !Qual->Decls.empty())
                {
                    TargetDef = Qual->Decls.front();
                }
                break;
            }
        }

        if (const auto* Header = TargetDef.valid() ? Session.findLoadedDeclHeader(TargetDef) : nullptr)
        {
            if (Header->Kind == SemDeclKind::TypeAlias)
            {
                return resolveTypeAlias(TargetDef, nullptr, Source, Node.getSourceRange());
            }
            if (Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface)
            {
                const auto InitFlags = Header->IsOpaqueFfi ? hir::TypeFlags::IsOpaqueFfi : hir::TypeFlags::None;
                return Session.typeTable().internNominal(TargetDef, InitFlags);
            }
        }

        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Missing->Span, {}, std::string(Names.text(Missing->name()->identifier()))));
        return Session.typeTable().builtinError();
    }

    hir::TypeId TypeResolver::resolveFuncType(const frontend::ast::FuncType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst)
    {
        const core::SourceId Source = sourceForScope(Session, Scope);

        hir::AbiKind Abi = hir::AbiKind::Ink;
        bool HasExplicitAbi = false;
        if (!Node.Attributes.empty())
        {
            SyntaxMountTarget Mount;
            const std::span<const AppliedAttribute> EvalAttrs = AttrResolver.evalSyntaxNodeAttributes(Mount, Scope, Node.Attributes, MetaTargetBit::FuncType, 0U, false);
            if (!AttrDecoder.decodeForFuncType(EvalAttrs, Node.Spelling == frontend::ast::FuncTypeSpelling::FuncPtr, Abi, HasExplicitAbi, Source, Node.getSourceRange()))
            {
                return Session.typeTable().builtinError();
            }
        }

        if (Node.HasCVariadic)
        {
            const bool AbiAllowsVarargs = Abi == hir::AbiKind::C || Abi == hir::AbiKind::CDecl;
            if (Node.Spelling == frontend::ast::FuncTypeSpelling::FuncPtr || !AbiAllowsVarargs || !Session.target().supportsCVariadic())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedCVariadic>(Source, Node.VariadicSpan, {}, std::string(hir::describeAbi(Abi).DisplayName)));
                return Session.typeTable().builtinError();
            }
        }

        std::vector<hir::SemFuncParam> Params;
        Params.reserve(Node.Params.size());
        for (const frontend::ast::FuncTypeParam& ParamAst : Node.Params)
        {
            const hir::TypeId ParamTy = resolveTypeNode(ParamAst.Type, Scope, RefHygiene, TypePositionKind::ValueParam, ActiveSubst);
            if (ParamTy == Session.typeTable().builtinError())
            {
                return ParamTy;
            }
            hir::SemFuncParam Param;
            Param.Type = ParamTy;
            Params.push_back(Param);
        }

        const hir::TypeId ReturnTy = resolveTypeNode(Node.ReturnType, Scope, RefHygiene, TypePositionKind::ReturnType, ActiveSubst);
        if (ReturnTy == Session.typeTable().builtinError())
        {
            return ReturnTy;
        }

        hir::SemFuncSig Sig;
        Sig.Abi = Abi;
        Sig.Spelling = Node.Spelling;
        Sig.IsCVariadic = Node.HasCVariadic;
        Sig.Params = Params;
        Sig.ReturnType = ReturnTy;

        if (Abi != hir::AbiKind::Ink)
        {
            if (!Ffi.checkExternalFuncSignature({}, Sig, Source, Node.getSourceRange()))
            {
                return Session.typeTable().builtinError();
            }
        }

        return Session.typeTable().internFunc(Sig);
    }

    hir::TypeId TypeResolver::resolveParenType(const frontend::ast::ParenType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst)
    {
        static_cast<void>(RefHygiene);
        static_cast<void>(ActiveSubst);
        const core::SourceId Source = sourceForScope(Session, Scope);
        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidTypeofOperand>(Source, Node.getSourceRange(), {}, "dependent or parenthesized type expressions are not yet supported in Phase 1"));
        return Session.typeTable().builtinError();
    }

    hir::TypeFlags TypeResolver::computeNominalTypeFlags(hir::TypeId NominalType)
    {
        return Session.typeTable().get(NominalType).Flags;
    }

    bool TypeResolver::isPlainCopyableUnion(hir::TypeId UnionType) const noexcept
    {
        return hir::hasTypeFlag(Session.typeTable().get(UnionType).Flags, hir::TypeFlags::IsPlainUnion);
    }

    LayoutCalculator::LayoutCalculator(SemaSession& Session)
        : Session(Session)
    {
    }

    const hir::TypeLayout* LayoutCalculator::computeLayout(hir::TypeId Type, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        if (!Type.valid() || !Session.typeTable().requiresTargetLayout(Type))
        {
            return nullptr;
        }
        const QueryKey Key = QueryKey::makeType(QueryKind::TypeLayoutCompute, Type);
        QueryGuard Guard(Session.queryEngine(), Key, TriggerSource, TriggerSpan);
        if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
        {
            return Session.layoutTable().findLayout(Type);
        }
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return nullptr;
        }
        // A target or a metadata reader may have supplied a fixed layout directly.
        if (const hir::TypeLayout* Fixed = Session.layoutTable().findLayout(Type))
        {
            return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed ? Fixed : nullptr;
        }

        const hir::SemType& Info = Session.typeTable().get(Type);
        const target::TargetContext& Target = Session.target();
        const std::uint64_t PtrSize = Target.pointerByteWidth();
        const std::uint64_t PtrAlign = Target.pointerAlignment();
        const std::uint64_t SizeLimit = (std::uint64_t{1} << (static_cast<unsigned>(Target.pointerWidth()) - 1U)) - 1U;
        const auto TooLarge = [&]() -> const hir::TypeLayout*
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaObjectSizeExceedsIsizeMax>(TriggerSource, TriggerSpan, {}, ">" + std::to_string(SizeLimit), sema::formatTypeName(Session, Type)));
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return nullptr;
        };
        const auto Align = [SizeLimit](std::uint64_t& Offset, std::uint64_t Alignment)
        {
            if (Alignment == 0U || Alignment > SizeLimit)
            {
                return false;
            }
            const auto Padding = (Alignment - Offset % Alignment) % Alignment;
            if (Padding > SizeLimit - Offset)
            {
                return false;
            }
            Offset += Padding;
            return true;
        };

        hir::TypeLayout Layout;
        Layout.Type = Type;

        switch (Info.Kind)
        {
        case hir::SemTypeKind::Bool:
            Layout.ByteSize = 1U;
            Layout.ByteAlign = 1U;
            break;
        case hir::SemTypeKind::Char:
            Layout.ByteSize = 4U;
            Layout.ByteAlign = Target.integerAlignment(32U);
            break;
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::UInt:
            Layout.ByteSize = static_cast<std::uint64_t>(Info.BitWidth) / 8U;
            Layout.ByteAlign = Target.integerAlignment(Info.BitWidth);
            break;
        case hir::SemTypeKind::ISize:
        case hir::SemTypeKind::USize:
        case hir::SemTypeKind::Pointer:
        case hir::SemTypeKind::Reference:
            Layout.ByteSize = PtrSize;
            Layout.ByteAlign = PtrAlign;
            break;
        case hir::SemTypeKind::Float32:
            Layout.ByteSize = 4U;
            Layout.ByteAlign = Target.floatAlignment(32U);
            break;
        case hir::SemTypeKind::Float64:
            Layout.ByteSize = 8U;
            Layout.ByteAlign = Target.floatAlignment(64U);
            break;
        case hir::SemTypeKind::String:
        case hir::SemTypeKind::Slice:
            Layout.ByteSize = PtrSize * 2U;
            Layout.ByteAlign = PtrAlign;
            break;
        case hir::SemTypeKind::Function:
            if (Info.FuncSig != nullptr && hir::isSingleSlotFunction(*Info.FuncSig))
            {
                Layout.ByteSize = PtrSize;
                Layout.ByteAlign = PtrAlign;
            }
            else
            {
                Layout.ByteSize = PtrSize * 2U;
                Layout.ByteAlign = PtrAlign;
            }
            break;
        case hir::SemTypeKind::Array:
            {
                const hir::TypeLayout* Elem = computeLayout(Info.ElementType, TriggerSource, TriggerSpan);
                if (Elem == nullptr)
                {
                    static_cast<void>(Guard.finish(QueryOutcome::Failure));
                    return nullptr;
                }
                Layout.ByteAlign = Elem->ByteAlign;
                if (Info.ArrayCount != 0U && Elem->ByteSize > SizeLimit / Info.ArrayCount)
                {
                    return TooLarge();
                }
                Layout.ByteSize = Elem->ByteSize * Info.ArrayCount;
                break;
            }
        case hir::SemTypeKind::Tuple:
            {
                std::uint64_t Offset = 0U;
                std::uint64_t MaxAlign = 1U;
                for (const hir::TypeId ElemType : Info.TupleElements)
                {
                    const hir::TypeLayout* Elem = computeLayout(ElemType, TriggerSource, TriggerSpan);
                    if (Elem == nullptr)
                    {
                        static_cast<void>(Guard.finish(QueryOutcome::Failure));
                        return nullptr;
                    }
                    MaxAlign = std::max(MaxAlign, Elem->ByteAlign);
                    if (!Align(Offset, Elem->ByteAlign) || Elem->ByteSize > SizeLimit - Offset)
                    {
                        return TooLarge();
                    }
                    Offset += Elem->ByteSize;
                }
                Layout.ByteAlign = MaxAlign;
                if (!Align(Offset, MaxAlign))
                {
                    return TooLarge();
                }
                Layout.ByteSize = Offset;
                break;
            }
        default:
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnavailableTypeLayout>(TriggerSource, TriggerSpan, {}, sema::formatTypeName(Session, Type)));
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return nullptr;
        }

        Layout.RequiredAlign = Layout.ByteAlign;
        if (Guard.finish(QueryOutcome::Success) != QueryStatus::Completed)
        {
            return nullptr;
        }
        Session.layoutTable().storeLayout(Type, Layout);
        return Session.layoutTable().findLayout(Type);
    }

    FfiValidator::FfiValidator(SemaSession& Session)
        : Session(Session)
    {
    }

    bool FfiValidator::checkFfiSafety(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span)
    {
        if (!Type.valid() || Type == Session.typeTable().builtinError())
        {
            return false;
        }

        const hir::SemType& Info = Session.typeTable().get(Type);
        if (IsReturnPosition && Info.Kind == hir::SemTypeKind::Void)
        {
            return true;
        }

        QueryGuard Guard(Session.queryEngine(), QueryKey::makeType(QueryKind::FfiSafetyCheck, Type), Source, Span);
        if (Guard.enterResult() != QueryEnterResult::Entered && Guard.enterResult() != QueryEnterResult::CacheHitCompleted)
        {
            return false;
        }
        if (const std::optional<bool> Cached = Session.findFfiSafety(Type); Cached.has_value())
        {
            if (Guard.enterResult() == QueryEnterResult::Entered && Guard.finish(QueryOutcome::Success) != QueryStatus::Completed)
            {
                return false;
            }
            if (!*Cached)
            {
                const std::string TypeName = sema::formatTypeName(Session, Type);
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaFfiUnsafeType>(Source, Span, {}, TypeName, std::string(hir::describeAbi(Abi).DisplayName), "type is not C-ABI compatible"));
            }
            return *Cached;
        }
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return false;
        }

        bool Safe = false;
        std::string Reason = "type is not C-ABI compatible";
        switch (Info.Kind)
        {
        case hir::SemTypeKind::Bool:
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::UInt:
        case hir::SemTypeKind::ISize:
        case hir::SemTypeKind::USize:
        case hir::SemTypeKind::Float32:
        case hir::SemTypeKind::Float64:
        case hir::SemTypeKind::Char:
            Safe = true;
            break;
        case hir::SemTypeKind::Pointer:
            {
                const hir::SemType& Pointee = Session.typeTable().get(Info.ElementType);
                if (Pointee.Kind == hir::SemTypeKind::Reference)
                {
                    Safe = false;
                    Reason = "pointer to reference is not FFI-safe";
                }
                else if (hir::hasTypeFlag(Pointee.Flags, hir::TypeFlags::IsOpaqueFfi))
                {
                    Safe = true;
                }
                else
                {
                    Safe = checkFfiSafety(Info.ElementType, Abi, false, Source, Span);
                }
                break;
            }
        case hir::SemTypeKind::Function:
            if (Info.FuncSig != nullptr && Info.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::Func && Info.FuncSig->Abi != hir::AbiKind::Ink)
            {
                Safe = true;
            }
            else
            {
                Safe = false;
                Reason = "Ink function values and func_ptr are not C-ABI compatible";
            }
            break;
        case hir::SemTypeKind::String:
            Safe = false;
            Reason = "'string' is an Ink-owned RAII type and not FFI-safe";
            break;
        case hir::SemTypeKind::Reference:
            Safe = false;
            Reason = "references are not permitted in non-Ink ABI signatures; use pointers";
            break;
        default:
            Safe = false;
            break;
        }

        if (Guard.finish(QueryOutcome::Success) != QueryStatus::Completed)
        {
            return false;
        }
        Session.storeFfiSafety(Type, Safe);
        if (!Safe)
        {
            const std::string TypeName = sema::formatTypeName(Session, Type);
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaFfiUnsafeType>(Source, Span, {}, TypeName, std::string(hir::describeAbi(Abi).DisplayName), Reason));
        }
        return Safe;
    }

    bool FfiValidator::checkExternalFuncSignature(hir::DefId FuncDef, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span)
    {
        static_cast<void>(FuncDef);
        const target::TargetContext& Target = Session.target();
        const target::CallingConvention Cc = hir::toCallingConvention(Sig.Abi);
        if (!Target.supportsCallingConvention(Cc))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedAbi>(Source, Span, {}, std::string(hir::describeAbi(Sig.Abi).DisplayName)));
            return false;
        }

        if (Sig.IsCVariadic)
        {
            const bool AbiAllows = Sig.Abi == hir::AbiKind::C || Sig.Abi == hir::AbiKind::CDecl;
            if (!AbiAllows || !Target.supportsCVariadic())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedCVariadic>(Source, Span, {}, std::string(hir::describeAbi(Sig.Abi).DisplayName)));
                return false;
            }
        }

        if (Sig.Abi == hir::AbiKind::Ink)
        {
            return true;
        }

        bool Ok = true;
        for (const hir::SemFuncParam& Param : Sig.Params)
        {
            if (!checkFfiSafety(Param.Type, Sig.Abi, false, Source, Span))
            {
                Ok = false;
            }
        }
        if (!checkFfiSafety(Sig.ReturnType, Sig.Abi, true, Source, Span))
        {
            Ok = false;
        }
        return Ok;
    }

    bool FfiValidator::checkExternalSymbolName(std::string_view SymbolName, core::SourceId Source, core::SourceRange Span) const
    {
        if (SymbolName.empty() || SymbolName.find('\0') != std::string_view::npos)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidExternalSymbolName>(Source, Span, {}, std::string(SymbolName)));
            return false;
        }
        return true;
    }

    OverloadCoexistenceChecker::OverloadCoexistenceChecker(SemaSession& Session)
        : Session(Session)
    {
    }

    bool OverloadCoexistenceChecker::checkModuleOverloads(ModuleId Module)
    {
        const SourceModuleProvider* SrcMod = Session.getSourceModule(Module);
        if (SrcMod == nullptr || !SrcMod->rootScope().valid())
        {
            return true;
        }

        bool AllOk = true;
        const LexicalScopeNode& Root = Session.nameResolver().scope(SrcMod->rootScope());
        for (const auto& [Name, Entries] : Root.Symbols)
        {
            if (Entries.size() <= 1U)
            {
                continue;
            }
            const std::string NameStr(core::NamePool::instance().text(Name));
            for (std::size_t I = 0; I < Entries.size(); ++I)
            {
                const SemDeclHeader* LeftHdr = Session.findLoadedDeclHeader(Entries[I].Def);
                if (LeftHdr == nullptr || LeftHdr->Kind != SemDeclKind::Function)
                {
                    continue;
                }
                const SemFunctionDetail* LeftFn = Session.findFunctionDetail(Entries[I].Def);
                if (LeftFn == nullptr)
                {
                    continue;
                }
                const bool LeftIsInit = LeftHdr->DecodedAttrs != nullptr && LeftHdr->DecodedAttrs->IsInitHook;

                for (std::size_t J = I + 1U; J < Entries.size(); ++J)
                {
                    if (Entries[I].Def == Entries[J].Def)
                    {
                        continue;
                    }
                    const SemDeclHeader* RightHdr = Session.findLoadedDeclHeader(Entries[J].Def);
                    if (RightHdr == nullptr || RightHdr->Kind != SemDeclKind::Function)
                    {
                        continue;
                    }
                    const SemFunctionDetail* RightFn = Session.findFunctionDetail(Entries[J].Def);
                    if (RightFn == nullptr)
                    {
                        continue;
                    }
                    const bool RightIsInit = RightHdr->DecodedAttrs != nullptr && RightHdr->DecodedAttrs->IsInitHook;

                    bool Conflict = false;
                    if (LeftIsInit || RightIsInit)
                    {
                        Conflict = true;
                    }
                    else if (LeftFn->Signature.Params.size() == RightFn->Signature.Params.size())
                    {
                        bool SameParams = true;
                        for (std::size_t P = 0; P < LeftFn->Signature.Params.size(); ++P)
                        {
                            const SemParamDetail& LP = LeftFn->Signature.Params[P];
                            const SemParamDetail& RP = RightFn->Signature.Params[P];
                            const hir::TypeId LTy = stripRefForOverload(LP.Type, Session.typeTable());
                            const hir::TypeId RTy = stripRefForOverload(RP.Type, Session.typeTable());
                            if (LTy != RTy)
                            {
                                SameParams = false;
                                break;
                            }
                            const bool LHasLabel = !LP.IsAnonymous && !LP.IsPack;
                            const bool RHasLabel = !RP.IsAnonymous && !RP.IsPack;
                            if (LHasLabel && RHasLabel && LP.Name != RP.Name)
                            {
                                SameParams = false;
                                break;
                            }
                        }
                        if (SameParams)
                        {
                            Conflict = true;
                        }
                    }

                    if (Conflict)
                    {
                        const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, LeftHdr->Origin.Source, LeftHdr->Origin.Span, {}}};
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(RightHdr->Origin.Source, RightHdr->Origin.Span, Notes, NameStr));
                        AllOk = false;
                    }
                }
            }
        }
        return AllOk;
    }

    bool OverloadCoexistenceChecker::checkNominalOverloads(hir::TypeId NominalType)
    {
        static_cast<void>(NominalType);
        return true;
    }
} // namespace ink::sema
