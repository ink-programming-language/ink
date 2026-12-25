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
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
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

    hir::TypeId TypeResolver::resolveTypeNode(const frontend::ast::TypeNode* Node, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst, bool InsideComptimeContext)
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
                const hir::TypeId Pointee = resolveTypeNode(PtrNode->Inner, Scope, RefHygiene, TypePositionKind::PointerPointee, ActiveSubst, InsideComptimeContext);
                if (Pointee == Session.typeTable().builtinError())
                {
                    return Pointee;
                }
                Resolved = Session.typeTable().internPointer(Pointee, PtrNode->IsConst ? hir::Qualifier::Const : hir::Qualifier::Mut);
                break;
            }
        case frontend::ast::TypeKind::Reference:
            {
                const auto* RefNode = frontend::ast::cast<frontend::ast::ReferenceType>(Node);
                const hir::TypeId Referent = resolveTypeNode(RefNode->Inner, Scope, RefHygiene, TypePositionKind::ReferenceReferent, ActiveSubst, InsideComptimeContext);
                if (Referent == Session.typeTable().builtinError())
                {
                    return Referent;
                }
                Resolved = Session.typeTable().internReference(Referent, RefNode->IsConst ? hir::Qualifier::Const : hir::Qualifier::Mut);
                break;
            }
        case frontend::ast::TypeKind::Named:
            Resolved = resolveNamedType(*frontend::ast::cast<frontend::ast::NamedType>(Node), Scope, RefHygiene, ActiveSubst, InsideComptimeContext);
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
            if (!validateTypeForPosition(Resolved, Position, InsideComptimeContext, Source, Node->getSourceRange()))
            {
                return Session.typeTable().builtinError();
            }
        }
        return Resolved;
    }

    hir::TypeId TypeResolver::resolveTypeExpr(const frontend::ast::Expr* Expr, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst, bool InsideComptimeContext)
    {
        const auto* Node = typeSyntaxFromExpr(Session.syntheticAstContext(), Expr);
        if (Node == nullptr && Expr != nullptr)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedSyntax>(sourceForScope(Session, Scope), Expr->getSourceRange(), {}, "non-type expression in " + std::string(typePositionContextName(Position))));
        }
        return resolveTypeNode(Node, Scope, RefHygiene, Position, ActiveSubst, InsideComptimeContext);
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

        const LintSnapshotGuard LintGuard(Session.lintScopes(), Header->InheritedAllowLintMask);
        const auto* AliasAst = frontend::ast::cast<frontend::ast::TypeAliasDecl>(Header->AstDecl);
        const frontend::ast::Expr* TargetExpr = AliasAst->AliasedExpr;
        const auto* Target = typeSyntaxFromExpr(Session.syntheticAstContext(), TargetExpr);
        const auto Resolved = resolveTypeNode(Target, Header->LexicalScope, Header->Hygiene, TypePositionKind::GeneralTypeExpr, InstanceKey, Header->IsComptime);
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
        Session.storeTypeAliasDetail(AliasDef, Detail, InstanceKey);
        if (Guard.finish(QueryOutcome::Success) != QueryStatus::Completed)
        {
            return Session.typeTable().builtinError();
        }
        return Resolved;
    }

    hir::TypeId TypeResolver::resolveNamedType(const frontend::ast::NamedType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst, bool InsideComptimeContext)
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
        const auto LeafName = Leaf.name()->identifier();
        const auto LeafText = Names.text(LeafName);

        const auto ResolveSliceConstructor = [&](bool IsMutable) -> hir::TypeId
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
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaNamedArgOnBuiltinType>(Source, Arg.Span, {}, std::string(LeafText)));
                    return Session.typeTable().builtinError();
                }
            }
            if (Args->size() != 1U || Args->front().IsPackExpansion || Args->front().Value == nullptr)
            {
                return Unsupported(Suffix.Span, "builtin type argument list");
            }
            const auto Element = resolveTypeExpr(Args->front().Value, Scope, RefHygiene, TypePositionKind::ArrayOrSliceElement, ActiveSubst, InsideComptimeContext);
            return Element == Session.typeTable().builtinError() ? Element : Session.typeTable().internSlice(Element, IsMutable ? hir::Qualifier::Mut : hir::Qualifier::Const);
        };

        const auto ResolveBuiltinPrimitiveOrNamed = [&]() -> std::optional<hir::TypeId>
        {
            const auto& Types = Session.typeTable();
            const hir::TypeId Builtin = Types.lookupBuiltin(LeafText);
            if (Builtin.valid())
            {
                if (Builtin == Types.builtinString())
                {
                    if (!Session.wellKnownItems().isBound(WellKnownItemKind::StringType))
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Node.getSourceRange(), {}, std::string("std.builtin.string")));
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

        const auto ResolveDeclTarget = [&](hir::DefId TargetDef) -> std::optional<hir::TypeId>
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
                return resolveTypeAlias(TargetDef, nullptr, Source, Node.getSourceRange());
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
            const auto Lookup = Session.nameResolver().lookupUnqualified(Scope, LeafName, RefHygiene, UseScope.CurrentOrder);
            if (!Lookup.has_value())
            {
                Session.recordModuleLoadFailure(Lookup.error());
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
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Leaf.Span, {}, std::string(LeafText)));
            return Session.typeTable().builtinError();
        }

        std::vector<core::Name> SegNames;
        SegNames.reserve(Node.Segments.size());
        for (const auto& Segment : Node.Segments)
        {
            SegNames.push_back(Segment.name()->identifier());
        }

        const auto Qual = Session.nameResolver().resolveQualifiedPath(Scope, SegNames, RefHygiene, UseScope.CurrentOrder, Source, Node.getSourceRange());
        if (!Qual.has_value())
        {
            Session.recordModuleLoadFailure(Qual.error());
            return Session.typeTable().builtinError();
        }
        if (Qual->WasPrivate)
        {
            const ModuleInterface* TargetMod = Qual->TargetModule.has_value() ? Session.getModule(*Qual->TargetModule) : nullptr;
            const std::string TargetModName = TargetMod != nullptr ? std::string(TargetMod->canonicalPath()) : std::string{};
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaPrivateAccessViolation>(Source, Leaf.Span, {}, std::string(LeafText), TargetModName));
            return Session.typeTable().builtinError();
        }
        if (Qual->WasInitHook)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInitHookDirectReferenceForbidden>(Source, Leaf.Span, {}, std::string(LeafText)));
            return Session.typeTable().builtinError();
        }
        if (Qual->Kind == LookupOutcomeKind::AmbiguousModuleAndSymbol)
        {
            const std::size_t AmbigIdx = std::min(Qual->FailedSegmentIndex, Node.Segments.size() - 1U);
            const auto& AmbigSeg = Node.Segments[AmbigIdx];
            const ModuleInterface* TargetMod = Qual->TargetModule.has_value() ? Session.getModule(*Qual->TargetModule) : nullptr;
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaImportAmbiguousModuleOrSymbol>(Source, AmbigSeg.Span, {}, std::string(Names.text(AmbigSeg.name()->identifier())), TargetMod != nullptr ? std::string(TargetMod->canonicalPath()) : std::string{}));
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
        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Missing.Span, {}, std::string(Names.text(Missing.name()->identifier()))));
        return Session.typeTable().builtinError();
    }

    hir::TypeId TypeResolver::resolveFuncType(const frontend::ast::FuncType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst)
    {
        const core::SourceId Source = sourceForScope(Session, Scope);

        hir::AbiKind Abi = hir::AbiKind::Ink;
        bool HasExplicitAbi = false;
        std::uint64_t FuncTypeAllowMask = 0U;
        if (!Node.Attributes.empty())
        {
            SyntaxMountTarget Mount;
            const std::span<const AppliedAttribute> EvalAttrs = AttrResolver.evalSyntaxNodeAttributes(Mount, Scope, Node.Attributes, MetaTargetBit::FuncType, AttributeScope::TopLevel, false);
            FuncTypeAllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
            if (!AttrDecoder.decodeForFuncType(EvalAttrs, Node.Spelling == frontend::ast::FuncTypeSpelling::FuncPtr, Abi, HasExplicitAbi, Source, Node.getSourceRange()))
            {
                return Session.typeTable().builtinError();
            }
        }
        const AllowScopeGuard FuncTypeAllowGuard(Session.lintScopes(), FuncTypeAllowMask);

        const target::CallingConvention Cc = hir::toCallingConvention(Abi);
        if (Abi != hir::AbiKind::Ink && !Session.target().supportsCallingConvention(Cc))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedAbi>(Source, Node.getSourceRange(), {}, std::string(hir::describeAbi(Abi).DisplayName)));
            return Session.typeTable().builtinError();
        }

        if (Node.HasCVariadic)
        {
            if (Node.Spelling == frontend::ast::FuncTypeSpelling::FuncPtr || !Session.target().supportsVariadicCallingConvention(Cc))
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
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidGeneratorDeclaration>(Header->Origin.Source, FnAst->modifiers().GeneratorSpan, {}, "generator signatures require a generator type"));
            }
            else
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidAsyncDeclaration>(Header->Origin.Source, FnAst->modifiers().AsyncSpan, {}, "async signatures require a task type"));
            }
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }

        bool SigOk = true;
        SemFunctionDetail Detail;
        Detail.HasBody = FnAst->Body != nullptr;
        Detail.IsComptimeOnly = Header->IsComptime;
        Detail.IsNoReturn = Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsNoReturn;
        Detail.Signature.CanonicalSig.Abi = (Header->DecodedAttrs != nullptr && Header->DecodedAttrs->HasExplicitAbi) ? Header->DecodedAttrs->ExplicitAbi : hir::AbiKind::Ink;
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

            if (PDetail.Name != core::NAME_None && !Session.nameResolver().validateProtocolName(PDetail.Name, SemDeclKind::Param, Header->Origin.Source, Normal->Name.Span))
            {
                SigOk = false;
            }
            if (!PDetail.IsAnonymous && PDetail.Name != core::NAME_None && !SeenParamNames.insert(PDetail.Name).second)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(Header->Origin.Source, Normal->Name.Span, {}, std::string(core::NamePool::instance().text(PDetail.Name))));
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
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaMutRefParamDefaultForbidden>(Header->Origin.Source, ParamNode.Span, {}, PDetail.Name != core::NAME_None ? std::string(core::NamePool::instance().text(PDetail.Name)) : std::string("_")));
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
