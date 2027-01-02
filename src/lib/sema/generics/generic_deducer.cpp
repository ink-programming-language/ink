#include "ink/sema/query/query_engine.h"
#include "ink/sema/generics/generic_deducer.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/generics/template_phase1.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/resolve/qualified_path_util.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace ink::sema
{
    namespace
    {
        namespace ast = frontend::ast;

        std::optional<std::size_t> findParamIndex(const TemplateSkeleton& Skeleton, core::Name Name) noexcept
        {
            for (std::size_t I = 0U; I < Skeleton.Params.size(); ++I)
            {
                if (Skeleton.Params[I].Name == Name)
                {
                    return I;
                }
            }
            return std::nullopt;
        }

        const hir::GenericArg* findBoundPackArg(const SemaSession& Session, ScopeId StartScope, core::Name PackName) noexcept
        {
            for (ScopeId Cur = StartScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
            {
                const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                if (const auto It = Bound.find(PackName); It != Bound.end() && It->second.isPack())
                {
                    return &It->second;
                }
            }
            return nullptr;
        }

        // Recursively clones an AST TypeNode / Expr replacing names in SubstMap (used for transparent generic `using` alias expansion in deduction).
        const ast::TypeNode* substituteTypePattern(ast::ASTContext& Ctx, const ast::TypeNode* Node, const std::unordered_map<core::Name, const ast::Expr*>& SubstMap);

        const ast::Expr* substituteExprPattern(ast::ASTContext& Ctx, const ast::Expr* Expr, const std::unordered_map<core::Name, const ast::Expr*>& SubstMap)
        {
            INK_RETURN_IF(Expr == nullptr, nullptr);
            if (const auto* Id = ast::dynCast<ast::IdentifierExpr>(Expr))
            {
                if (const auto It = SubstMap.find(Id->Name); It != SubstMap.end())
                {
                    return It->second;
                }
                return Expr;
            }
            if (const auto* Paren = ast::dynCast<ast::ParenExpr>(Expr))
            {
                const auto* Inner = substituteExprPattern(Ctx, Paren->Inner, SubstMap);
                return Inner == Paren->Inner ? Expr : Ctx.make<ast::ParenExpr>(Inner, Paren->getSourceRange());
            }
            if (const auto* Unary = ast::dynCast<ast::UnaryExpr>(Expr))
            {
                const auto* Op = substituteExprPattern(Ctx, Unary->Operand, SubstMap);
                return Op == Unary->Operand ? Expr : Ctx.make<ast::UnaryExpr>(Unary->Op, Unary->OpSpan, Op, Unary->getSourceRange());
            }
            if (const auto* Sub = ast::dynCast<ast::SubscriptOrGenericExpr>(Expr))
            {
                const auto* Target = substituteExprPattern(Ctx, Sub->Target, SubstMap);
                std::vector<ast::GenericArg> NewArgs;
                NewArgs.reserve(Sub->Args.size());
                for (const auto& Arg : Sub->Args)
                {
                    ast::GenericArg Copy = Arg;
                    Copy.Value = substituteExprPattern(Ctx, Arg.Value, SubstMap);
                    NewArgs.push_back(Copy);
                }
                return Ctx.make<ast::SubscriptOrGenericExpr>(Target, Ctx.copySpan(NewArgs), Sub->IsOptional, Sub->getSourceRange());
            }
            if (const auto* Fn = ast::dynCast<ast::FuncTypeExpr>(Expr))
            {
                const auto* SubFn = ast::cast<ast::FuncType>(substituteTypePattern(Ctx, Fn->Type, SubstMap));
                return Ctx.make<ast::FuncTypeExpr>(SubFn, Fn->getSourceRange());
            }
            return Expr;
        }

        const ast::TypeNode* substituteTypePattern(ast::ASTContext& Ctx, const ast::TypeNode* Node, const std::unordered_map<core::Name, const ast::Expr*>& SubstMap)
        {
            INK_RETURN_IF(Node == nullptr, nullptr);
            switch (Node->getKind())
            {
            case ast::TypeKind::Pointer:
                {
                    const auto* P = ast::cast<ast::PointerType>(Node);
                    return Ctx.make<ast::PointerType>(substituteTypePattern(Ctx, P->Inner, SubstMap), P->IsConst, P->PrefixSpan, P->getSourceRange());
                }
            case ast::TypeKind::Reference:
                {
                    const auto* R = ast::cast<ast::ReferenceType>(Node);
                    return Ctx.make<ast::ReferenceType>(substituteTypePattern(Ctx, R->Inner, SubstMap), R->IsConst, R->PrefixSpan, R->getSourceRange());
                }
            case ast::TypeKind::Named:
                {
                    const auto* Named = ast::cast<ast::NamedType>(Node);
                    if (Named->Segments.size() == 1U && Named->Segments[0].Suffixes.empty() && Named->Segments[0].name() != nullptr && Named->Segments[0].name()->isIdentifier())
                    {
                        if (const auto It = SubstMap.find(Named->Segments[0].name()->identifier()); It != SubstMap.end())
                        {
                            if (const auto* Replaced = typeSyntaxFromExpr(Ctx, It->second))
                            {
                                return Replaced;
                            }
                        }
                    }
                    std::vector<ast::TypeSegment> NewSegs;
                    NewSegs.reserve(Named->Segments.size());
                    for (const auto& Seg : Named->Segments)
                    {
                        ast::TypeSegment Copy = Seg;
                        std::vector<ast::TypeSegmentSuffix> NewSuffixes;
                        for (const auto& Suffix : Seg.Suffixes)
                        {
                            if (const auto* Args = Suffix.genericArgs())
                            {
                                std::vector<ast::GenericArg> NewArgs;
                                NewArgs.reserve(Args->size());
                                for (const auto& Arg : *Args)
                                {
                                    ast::GenericArg ACopy = Arg;
                                    ACopy.Value = substituteExprPattern(Ctx, Arg.Value, SubstMap);
                                    NewArgs.push_back(ACopy);
                                }
                                NewSuffixes.push_back({Ctx.copySpan(NewArgs), Suffix.Span});
                            }
                            else
                            {
                                NewSuffixes.push_back(Suffix);
                            }
                        }
                        Copy.Suffixes = Ctx.copySpan(NewSuffixes);
                        NewSegs.push_back(Copy);
                    }
                    return Ctx.make<ast::NamedType>(Ctx.copySpan(NewSegs), Named->getSourceRange());
                }
            case ast::TypeKind::Func:
                {
                    const auto* Fn = ast::cast<ast::FuncType>(Node);
                    std::vector<ast::FuncTypeParam> NewParams;
                    NewParams.reserve(Fn->Params.size());
                    for (const auto& P : Fn->Params)
                    {
                        ast::FuncTypeParam PCopy = P;
                        PCopy.Type = substituteTypePattern(Ctx, P.Type, SubstMap);
                        NewParams.push_back(PCopy);
                    }
                    return Ctx.make<ast::FuncType>(Fn->Attributes, Fn->Spelling, Ctx.copySpan(NewParams), Fn->HasCVariadic, Fn->VariadicSpan, substituteTypePattern(Ctx, Fn->ReturnType, SubstMap), Fn->getSourceRange());
                }
            default:
                return Node;
            }
        }

        std::optional<hir::TypeId> findUniqueMatchingBaseOrInterface(const SemaSession& Session, hir::TypeId Concrete, hir::DefId TargetHolderDef)
        {
            std::vector<hir::TypeId> Matches;
            auto AddIfMatch = [&](hir::TypeId Cand)
            {
                INK_RETURN_IF(!Cand.valid(), );
                const auto& Info = Session.typeTable().get(Cand);
                if (Info.Kind == hir::SemTypeKind::NominalInstance && Info.NominalDef == TargetHolderDef)
                {
                    if (!std::ranges::contains(Matches, Cand))
                    {
                        Matches.push_back(Cand);
                    }
                }
            };

            for (hir::TypeId Cur = Concrete; Cur.valid();)
            {
                AddIfMatch(Cur);
                const auto* Info = Session.layoutTable().findNominalInfo(Cur);
                Cur = Info ? Info->DirectBaseType : hir::TypeId{};
            }
            if (const auto* Hier = Session.findNominalHierarchy(Concrete))
            {
                for (const hir::TypeId Iface : Hier->AllInterfaces)
                {
                    AddIfMatch(Iface);
                }
            }
            INK_RETURN_IF(Matches.size() != 1U, std::nullopt);
            return Matches.front();
        }

        hir::ForwardMode computeForwardMode(const SemaSession& Session, hir::TypeId ParamBaseType, const CallArgCandidateView& Arg, bool& OutValid)
        {
            OutValid = true;
            const auto& ParamInfo = Session.typeTable().get(ParamBaseType);
            const bool ParamIsInterface = hir::hasTypeFlag(ParamInfo.Flags, hir::TypeFlags::IsInterface);
            const bool ParamIsNonFinalClass = hir::hasTypeFlag(ParamInfo.Flags, hir::TypeFlags::IsClass);
            if (Arg.Category == hir::PlaceCategory::MutablePlace)
            {
                return hir::ForwardMode::MutRef;
            }
            if (Arg.Category == hir::PlaceCategory::ConstPlace)
            {
                return hir::ForwardMode::ConstRef;
            }
            // Rvalue case.
            if (ParamIsInterface)
            {
                // Concrete value implementing interface binds to ConstRef temporary; bare interface cannot be OwnedRvalue.
                if (Arg.Type.valid() && Arg.Type != ParamBaseType)
                {
                    return hir::ForwardMode::ConstRef;
                }
                OutValid = false;
                return hir::ForwardMode::OwnedRvalue;
            }
            if (ParamIsNonFinalClass && Arg.Type.valid() && Arg.Type != ParamBaseType)
            {
                // Derived class rvalue binds to ConstRef temporary.
                const SemDeclHeader* BaseHdr = ParamInfo.NominalDef.valid() ? Session.findLoadedDeclHeader(ParamInfo.NominalDef) : nullptr;
                const bool IsFinal = BaseHdr != nullptr && BaseHdr->DecodedAttrs != nullptr && BaseHdr->DecodedAttrs->IsFinal;
                if (!IsFinal)
                {
                    return hir::ForwardMode::ConstRef;
                }
            }
            return hir::ForwardMode::OwnedRvalue;
        }

        std::expected<bool, bool> evaluateShortCircuitBool(SemaSession& Session, const SemaServices& Services, const ast::Expr* Expr, ScopeId SubstScope, bool IsSfinaeContext, core::SourceId UseSource, core::SourceRange UseSpan, bool& OutHardError)
        {
            while (const auto* Paren = ast::dynCast<ast::ParenExpr>(Expr))
            {
                Expr = Paren->Inner;
            }
            INK_RETURN_IF(Expr == nullptr, std::unexpected(false));

            if (const auto* Bin = ast::dynCast<ast::BinaryExpr>(Expr))
            {
                if (Bin->Op == ast::BinaryOpKind::LogicalAnd)
                {
                    auto Left = evaluateShortCircuitBool(Session, Services, Bin->Left, SubstScope, IsSfinaeContext, UseSource, Bin->Left ? Bin->Left->getSourceRange() : UseSpan, OutHardError);
                    INK_RETURN_IF(!Left.has_value(), Left);
                    INK_RETURN_IF(!*Left, false);
                    return evaluateShortCircuitBool(Session, Services, Bin->Right, SubstScope, IsSfinaeContext, UseSource, Bin->Right ? Bin->Right->getSourceRange() : UseSpan, OutHardError);
                }
                if (Bin->Op == ast::BinaryOpKind::LogicalOr)
                {
                    auto Left = evaluateShortCircuitBool(Session, Services, Bin->Left, SubstScope, IsSfinaeContext, UseSource, Bin->Left ? Bin->Left->getSourceRange() : UseSpan, OutHardError);
                    INK_RETURN_IF(!Left.has_value(), Left);
                    INK_RETURN_IF(*Left, true);
                    return evaluateShortCircuitBool(Session, Services, Bin->Right, SubstScope, IsSfinaeContext, UseSource, Bin->Right ? Bin->Right->getSourceRange() : UseSpan, OutHardError);
                }
            }

            std::optional<SfinaeDiagTrap> Trap;
            if (IsSfinaeContext)
            {
                Trap.emplace(Session.diagEmitter());
            }
            const std::uint64_t HardBefore = Session.diagEmitter().hardErrorCount();
            const auto ValId = Services.Evaluate(Expr, std::nullopt, SubstScope, UseSource, nullptr);
            if (Trap && Trap->encounteredHardError())
            {
                OutHardError = true;
                return std::unexpected(true);
            }
            if (!Trap && Session.diagEmitter().hardErrorCount() > HardBefore)
            {
                OutHardError = true;
                return std::unexpected(true);
            }
            if (Trap && Trap->trappedSfinaeFailure())
            {
                return std::unexpected(false);
            }
            if (!ValId.has_value())
            {
                return std::unexpected(false);
            }

            const ComptimeValue& Val = Session.constValPool().get(*ValId);
            if (Val.Type != Session.typeTable().builtinBool() || Val.Kind != ComptimeValueKind::Bool)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaWhereConstraintNotBool>(UseSource, Expr->getSourceRange(), formatTypeName(Session, Val.Type));
                if (!Trap || Trap->encounteredHardError())
                {
                    OutHardError = true;
                    return std::unexpected(true);
                }
                return std::unexpected(false);
            }
            return Val.boolValue();
        }
    } // namespace

    WhereEvaluator::WhereEvaluator(SemaSession& Session, TypeResolver& Types, const SemaServices& Services)
        : Session(Session),
          Types(Types),
          Services(Services),
          Packs(Session)
    {
    }

    std::expected<bool, PendingExpansionWait> WhereEvaluator::evaluateWhereClause(const TemplateSkeleton& Skeleton, const hir::MonomorphKey& Subst, ScopeId SubstScope, WhereCursor& NextWhere, bool IsSfinaeContext, bool& OutHardError, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        static_cast<void>(Subst);
        static_cast<void>(UseSpan);
        OutHardError = false;
        INK_RETURN_IF(Skeleton.WhereAst == nullptr, true);

        const auto EvaluatePredicate = [&](const ast::WhereItem& Item) -> std::expected<bool, PendingExpansionWait>
        {
            if (Item.PackExpansion.has_value())
            {
                const PackLengthMap KnownPacks = PackExpander::buildPackLengthMap(Session, SubstScope);
                std::vector<core::Name> PackNames;
                std::size_t ExpandedLen = 0U;
                std::optional<SfinaeDiagTrap> PackTrap;
                if (IsSfinaeContext)
                {
                    PackTrap.emplace(Session.diagEmitter());
                }
                const bool PackOk = Packs.collectParticipatingPacks(Item, KnownPacks, PackNames, ExpandedLen, UseSource, Item.Span);
                if (PackTrap && PackTrap->encounteredHardError())
                {
                    OutHardError = true;
                    return false;
                }
                if (!PackOk)
                {
                    OutHardError = !IsSfinaeContext;
                    return false;
                }
                const ModuleId OwnerMod = Session.nameResolver().scope(SubstScope).OwnerModule;
                while (NextWhere.PackElement < ExpandedLen)
                {
                    const std::size_t ElemIdx = NextWhere.PackElement;
                    const ScopeId ElemScope = Session.nameResolver().createScope(SubstScope, OwnerMod, ScopeKind::TemplateParams);
                    Session.nameResolver().scope(ElemScope).ActiveSkeleton = Session.nameResolver().scope(SubstScope).ActiveSkeleton;
                    Session.nameResolver().scope(ElemScope).ActiveSyntaxRoot = Session.nameResolver().scope(SubstScope).ActiveSyntaxRoot;
                    for (const core::Name PName : PackNames)
                    {
                        for (ScopeId Cur = SubstScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
                        {
                            const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                            if (const auto It = Bound.find(PName); It != Bound.end() && It->second.isPack())
                            {
                                Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = It->second.packElements()[ElemIdx];
                                break;
                            }
                        }
                    }
                    const auto Eval = evaluateShortCircuitBool(Session, Services, Item.Predicate, ElemScope, IsSfinaeContext, UseSource, Item.Span, OutHardError);
                    INK_RETURN_IF(Session.queryEngine().hasPendingExpansionWait(), std::unexpected(PendingExpansionWait{}));
                    if (!Eval.has_value() || !*Eval)
                    {
                        return false;
                    }
                    ++NextWhere.PackElement;
                }
                NextWhere.PackElement = 0U;
            }
            else
            {
                const auto Eval = evaluateShortCircuitBool(Session, Services, Item.Predicate, SubstScope, IsSfinaeContext, UseSource, Item.Span, OutHardError);
                INK_RETURN_IF(Session.queryEngine().hasPendingExpansionWait(), std::unexpected(PendingExpansionWait{}));
                INK_RETURN_IF(!Eval.has_value() || !*Eval, false);
                NextWhere.PackElement = 0U;
            }
            return true;
        };
        const auto Items = Skeleton.WhereAst->Items;
        while (NextWhere.Item < Items.size())
        {
            const ast::WhereItem& Item = Items[NextWhere.Item];
            if (const auto* SplicePred = ast::dynCast<ast::SpliceExpr>(Item.Predicate))
            {
                std::optional<hir::ConstValId> ValId;
                if (SplicePred->Substitution.isBound())
                {
                    ValId = Session.findBoundSplicePayload(SplicePred->Substitution, false);
                }
                else if (SplicePred->Inner != nullptr)
                {
                    ValId = Services.Evaluate(SplicePred->Inner, std::nullopt, SubstScope, UseSource, nullptr);
                }
                INK_RETURN_IF(Session.queryEngine().hasPendingExpansionWait(), std::unexpected(PendingExpansionWait{}));
                if (!ValId.has_value())
                {
                    OutHardError = !IsSfinaeContext;
                    return false;
                }
                const ComptimeValue& Val = Session.constValPool().get(*ValId);
                const ModuleId OwnerMod = Session.nameResolver().scope(SubstScope).OwnerModule;
                const HygieneId SiteHyg = Session.hygieneTable().rootHygieneForModule(OwnerMod);
                std::vector<SplicedCodeSlot> SplicedPreds;
                if (Item.PackExpansion.has_value())
                {
                    if (!Services.SpliceCodeSequence)
                    {
                        OutHardError = !IsSfinaeContext;
                        return false;
                    }
                    auto Seq = Services.SpliceCodeSequence(*ValId, ast::CodeSlotKind::Expr, SiteHyg, OwnerMod, SplicePred->DollarTokenOrdinal, UseSource, Item.Span);
                    if (!Seq)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Seq.error()));
                        OutHardError = !IsSfinaeContext;
                        return false;
                    }
                    SplicedPreds = std::move(*Seq);
                }
                else if (Val.Kind == ComptimeValueKind::CodeFragment)
                {
                    if (!Services.SpliceCodeFragment)
                    {
                        OutHardError = !IsSfinaeContext;
                        return false;
                    }
                    auto One = Services.SpliceCodeFragment(CodeFragmentId{Val.BlobOrFragmentId}, ast::CodeSlotKind::Expr, SiteHyg, OwnerMod, SplicePred->DollarTokenOrdinal, UseSource, Item.Span);
                    if (!One)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(One.error()));
                        OutHardError = !IsSfinaeContext;
                        return false;
                    }
                    SplicedPreds.push_back(std::move(*One));
                }
                else
                {
                    if (Val.Kind != ComptimeValueKind::Bool || !Val.boolValue())
                    {
                        ++NextWhere.Item;
                        NextWhere.PackElement = 0U;
                        return false;
                    }
                    ++NextWhere.Item;
                    NextWhere.PackElement = 0U;
                    continue;
                }
                while (NextWhere.SpliceElement < SplicedPreds.size())
                {
                    const auto& OnePred = SplicedPreds[NextWhere.SpliceElement];
                    ast::WhereItem Restored{OnePred.Slot.Expression, std::nullopt, Item.Span};
                    if (const auto* Fragment = Session.findCodeFragment(OnePred.OriginFragment); Fragment && Fragment->IsWherePackExpansion)
                    {
                        Restored.PackExpansion = ast::TokenOrigin{Fragment->WherePackSource, Fragment->WherePackSpan, Fragment->WherePackTokenOrdinal};
                        Restored.Span = Fragment->Span;
                    }
                    const auto Value = EvaluatePredicate(Restored);
                    INK_RETURN_IF(!Value || !*Value, Value);
                    ++NextWhere.SpliceElement;
                }
                ++NextWhere.Item;
                NextWhere.SpliceElement = 0;
                continue;
            }
            const auto Value = EvaluatePredicate(Item);
            INK_RETURN_IF(!Value || !*Value, Value);
            ++NextWhere.Item;
        }
        return true;
    }

    GenericDeducer::GenericDeducer(SemaSession& Session, TypeResolver& Types, const SemaServices& Services)
        : Session(Session),
          Types(Types),
          Services(Services),
          Packs(Session),
          Where(Session, Types, Services)
    {
    }

    ScopeId GenericDeducer::buildSubstScope(const TemplateSkeleton& Skeleton, std::span<const ParamSlot> Slots, const hir::MonomorphKey* HostInstance) const
    {
        ScopeId ParentScope = Skeleton.DefinitionScope;
        if (HostInstance != nullptr)
        {
            std::vector<const hir::MonomorphKey*> Chain;
            for (const hir::MonomorphKey* Cur = HostInstance; Cur != nullptr; Cur = Cur->ParentInstance)
            {
                Chain.push_back(Cur);
            }
            std::reverse(Chain.begin(), Chain.end());
            ScopeId CurScope = Skeleton.DefinitionScope;
            if (!Chain.empty())
            {
                if (const auto OutermostRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Chain.front()->TemplateDef)); OutermostRes && *OutermostRes != nullptr)
                {
                    CurScope = (*OutermostRes)->DefinitionScope;
                }
            }
            for (const hir::MonomorphKey* Frame : Chain)
            {
                const auto FrameSkelRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Frame->TemplateDef));
                const TemplateSkeleton* FrameSkel = FrameSkelRes ? *FrameSkelRes : nullptr;
                const ScopeId NextScope = Session.nameResolver().createScope(CurScope, ModuleId{Frame->TemplateDef.ModuleIndex}, ScopeKind::TemplateParams, Frame->TemplateDef);
                auto& FrameNode = Session.nameResolver().scope(NextScope);
                FrameNode.ActiveInstance = Frame;
                FrameNode.ActiveSkeleton = FrameSkel;
                FrameNode.ActiveSyntaxRoot = SyntaxRootId{0U};
                if (const auto* Cont = Session.findExpandedContainer(Frame->TemplateDef, Frame); Cont != nullptr && Cont->ContainerScope.valid())
                {
                    FrameNode.BoundSelfType = Session.nameResolver().scope(Cont->ContainerScope).BoundSelfType;
                }
                else if (const auto InstTy = Session.typeTable().findNominal(Frame->TemplateDef, Frame))
                {
                    FrameNode.BoundSelfType = *InstTy;
                }
                if (FrameSkel != nullptr)
                {
                    for (std::size_t I = 0U; I < FrameSkel->Params.size() && I < Frame->CanonicalArgs.size(); ++I)
                    {
                        FrameNode.BoundTemplateArgs[FrameSkel->Params[I].Name] = Frame->CanonicalArgs[I];
                    }
                }
                CurScope = NextScope;
            }
            ParentScope = CurScope;
        }
        const ScopeId SubstScope = Session.nameResolver().createScope(ParentScope, Skeleton.OriginModule, ScopeKind::TemplateParams, Skeleton.TemplateDef);
        auto& Node = Session.nameResolver().scope(SubstScope);
        Node.ActiveSkeleton = &Skeleton;
        Node.ActiveSyntaxRoot = SyntaxRootId{0U};
        for (std::size_t I = 0U; I < Skeleton.Params.size() && I < Slots.size(); ++I)
        {
            if (Slots[I].Bound.has_value())
            {
                Node.BoundTemplateArgs[Skeleton.Params[I].Name] = *Slots[I].Bound;
            }
        }
        if (HostInstance == nullptr && ast::isa<ast::FuncDecl>(Skeleton.AstDecl))
        {
            if (const SemDeclHeader* DefHdr = Session.findLoadedDeclHeader(Skeleton.TemplateDef); DefHdr != nullptr)
            {
                const bool IsNominal = DefHdr->Kind == SemDeclKind::Struct || DefHdr->Kind == SemDeclKind::Class || DefHdr->Kind == SemDeclKind::Union || DefHdr->Kind == SemDeclKind::Enum || DefHdr->Kind == SemDeclKind::Interface;
                if (IsNominal)
                {
                    const auto OwnerSkelRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Skeleton.TemplateDef));
                    const std::size_t OwnerParamCount = (OwnerSkelRes && *OwnerSkelRes != nullptr) ? (*OwnerSkelRes)->Params.size() : Skeleton.Params.size();
                    if (OwnerParamCount <= Slots.size())
                    {
                        bool AllOwnerBound = true;
                        std::vector<hir::GenericArg> OwnerArgs;
                        OwnerArgs.reserve(OwnerParamCount);
                        for (std::size_t I = 0U; I < OwnerParamCount; ++I)
                        {
                            if (!Slots[I].Bound.has_value())
                            {
                                AllOwnerBound = false;
                                break;
                            }
                            OwnerArgs.push_back(*Slots[I].Bound);
                        }
                        if (AllOwnerBound)
                        {
                            const auto* OwnerKey = Session.internMonomorphKey({.TemplateDef = Skeleton.TemplateDef, .CanonicalArgs = std::move(OwnerArgs)});
                            const auto Existing = Session.typeTable().findNominal(Skeleton.TemplateDef, OwnerKey);
                            Session.nameResolver().scope(SubstScope).BoundSelfType = Existing.has_value() ? *Existing : Session.typeTable().internNominalInstance(Skeleton.TemplateDef, *OwnerKey, hir::TypeFlags::None);
                        }
                    }
                }
                else if (DefHdr->Kind == SemDeclKind::Extend)
                {
                    if (const ValidatedExtend* ValidExt = Session.findValidatedExtend(Skeleton.TemplateDef); ValidExt != nullptr && ValidExt->Template != nullptr && ValidExt->TargetPattern != nullptr)
                    {
                        const std::size_t ExtParamCount = ValidExt->Template->Params.size();
                        bool AllExtBound = ExtParamCount <= Slots.size();
                        for (std::size_t I = 0U; AllExtBound && I < ExtParamCount; ++I)
                        {
                            if (!Slots[I].Bound.has_value())
                            {
                                AllExtBound = false;
                            }
                        }
                        if (AllExtBound)
                        {
                            SfinaeDiagTrap Trap(Session.diagEmitter());
                            const hir::TypeId TargetTy = Types.resolveTypeNode(ValidExt->TargetPattern, SubstScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
                            if (!Trap.encounteredHardError() && TargetTy.valid() && TargetTy != Session.typeTable().builtinError())
                            {
                                Session.nameResolver().scope(SubstScope).BoundSelfType = TargetTy;
                            }
                        }
                    }
                }
            }
        }
        return SubstScope;
    }

    std::optional<hir::GenericArg> GenericDeducer::evaluateSingleExplicitArg(const TemplateParamDesc& Param, const ast::Expr* Expr, ScopeId EvalScope, ScopeId ValueTypeResolveScope, core::SourceId Source, core::SourceRange Span, bool IsSfinaeContext, bool& OutHardError)
    {
        INK_RETURN_IF(Expr == nullptr, std::nullopt);
        std::optional<SfinaeDiagTrap> Trap;
        if (IsSfinaeContext)
        {
            Trap.emplace(Session.diagEmitter());
        }
        const std::uint64_t HardBefore = Session.diagEmitter().hardErrorCount();

        if (Param.IsTypeParam)
        {
            const hir::TypeId Resolved = Types.resolveTypeExpr(Expr, EvalScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
            if (Trap && Trap->encounteredHardError())
            {
                OutHardError = true;
                return std::nullopt;
            }
            if (!Trap && Session.diagEmitter().hardErrorCount() > HardBefore)
            {
                OutHardError = true;
                return std::nullopt;
            }
            if (!Resolved.valid() || Resolved == Session.typeTable().builtinError() || (Trap && Trap->trappedSfinaeFailure()))
            {
                return std::nullopt;
            }
            return hir::GenericArg::makeType(Resolved);
        }

        hir::TypeId ExpectedValType = Param.ResolvedValueParamType;
        if (!ExpectedValType.valid() && Param.ValueParamTypeAst != nullptr)
        {
            const ScopeId TypeScope = ValueTypeResolveScope.valid() ? ValueTypeResolveScope : EvalScope;
            ExpectedValType = Types.resolveTypeNode(Param.ValueParamTypeAst, TypeScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
            if (Trap && Trap->encounteredHardError())
            {
                OutHardError = true;
                return std::nullopt;
            }
            if (!ExpectedValType.valid() || ExpectedValType == Session.typeTable().builtinError())
            {
                return std::nullopt;
            }
            if (!TemplatePhase1Checker::isValidValueGenericParamType(Session, ExpectedValType))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidValueGenericType>(Source, Param.Span, formatTypeName(Session, ExpectedValType));
                if (!Trap || Trap->encounteredHardError())
                {
                    OutHardError = true;
                }
                return std::nullopt;
            }
        }

        const auto ValId = Services.Evaluate(Expr, ExpectedValType.valid() ? std::optional{ExpectedValType} : std::nullopt, EvalScope, Source, nullptr);
        if (Trap && Trap->encounteredHardError())
        {
            OutHardError = true;
            return std::nullopt;
        }
        if (!Trap && Session.diagEmitter().hardErrorCount() > HardBefore)
        {
            OutHardError = true;
            return std::nullopt;
        }
        if (!ValId.has_value() || (Trap && Trap->trappedSfinaeFailure()))
        {
            return std::nullopt;
        }
        ComptimeValue Val = Session.constValPool().get(*ValId);
        if (ExpectedValType.valid() && Val.Type != ExpectedValType)
        {
            Val.Type = ExpectedValType;
        }
        const auto Interned = Session.constValPool().internValueArgument(Session.typeTable(), std::move(Val));
        if (!Interned.has_value())
        {
            if (!IsSfinaeContext)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidValueGenericType>(Source, Span, formatTypeName(Session, ExpectedValType));
                OutHardError = true;
            }
            return std::nullopt;
        }
        return *Interned;
    }

    bool GenericDeducer::bindExplicitArgs(const TemplateSkeleton& Skeleton, std::span<const ast::GenericArg> ExplicitArgs, ScopeId CallScope, std::vector<ParamSlot>& Slots, bool& PackLocked, bool IsSfinaeContext, core::SourceId Source, core::SourceRange Span, DeductionResult& OutFail, std::size_t FirstExplicit)
    {
        // Expand any pack-expanded explicit generic args (e.g. count[Us...](1, 2)) from CallScope first.
        struct ExpandedExplicitArg
        {
                std::optional<core::Name> Label;
                const ast::Expr* Expr = nullptr;
                std::optional<hir::GenericArg> Prebound;
                core::SourceRange Span;
        };

        std::vector<ExpandedExplicitArg> FlatArgs;
        const PackLengthMap CallerPacks = PackExpander::buildPackLengthMap(Session, CallScope);
        for (const ast::GenericArg& Arg : ExplicitArgs)
        {
            if (Arg.IsPackExpansion)
            {
                std::vector<core::Name> PackNames;
                std::size_t Len = 0U;
                if (!Packs.collectParticipatingPacks(Arg.Value, CallerPacks, PackNames, Len, Source, Arg.Span))
                {
                    OutFail.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return false;
                }
                const auto* BareId = ast::dynCast<ast::IdentifierExpr>(Arg.Value);
                if (BareId != nullptr && PackNames.size() == 1U && PackNames[0] == BareId->Name)
                {
                    for (ScopeId Cur = CallScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
                    {
                        const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                        if (const auto It = Bound.find(BareId->Name); It != Bound.end() && It->second.isPack())
                        {
                            for (const hir::GenericArg& Elem : It->second.packElements())
                            {
                                FlatArgs.push_back({std::nullopt, nullptr, Elem, Arg.Span});
                            }
                            break;
                        }
                    }
                }
                else
                {
                    const ModuleId CallerMod = Session.nameResolver().scope(CallScope).OwnerModule;
                    for (std::size_t I = 0U; I < Len; ++I)
                    {
                        const ScopeId ElemScope = Session.nameResolver().createScope(CallScope, CallerMod, ScopeKind::TemplateParams);
                        for (const core::Name PName : PackNames)
                        {
                            for (ScopeId Cur = CallScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
                            {
                                const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                                if (const auto It = Bound.find(PName); It != Bound.end() && It->second.isPack())
                                {
                                    Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = It->second.packElements()[I];
                                    break;
                                }
                            }
                        }
                        // Evaluate in element scope as type or value.
                        const hir::TypeId ElemTy = Types.resolveTypeExpr(Arg.Value, ElemScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
                        if (ElemTy.valid() && ElemTy != Session.typeTable().builtinError())
                        {
                            FlatArgs.push_back({std::nullopt, nullptr, hir::GenericArg::makeType(ElemTy), Arg.Span});
                        }
                        else
                        {
                            const auto ValId = Services.Evaluate(Arg.Value, std::nullopt, ElemScope, Source, nullptr);
                            if (!ValId)
                            {
                                OutFail.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                                return false;
                            }
                            const auto Interned = Session.constValPool().internValueArgument(Session.typeTable(), Session.constValPool().get(*ValId));
                            if (!Interned)
                            {
                                OutFail.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                                return false;
                            }
                            FlatArgs.push_back({std::nullopt, nullptr, *Interned, Arg.Span});
                        }
                    }
                }
            }
            else
            {
                std::optional<core::Name> Label;
                if (Arg.Label && Arg.Label->isIdentifier())
                {
                    Label = Arg.Label->identifier();
                }
                FlatArgs.push_back({Label, Arg.Value, std::nullopt, Arg.Span});
            }
        }

        const auto Fail = [&](std::string Msg, core::SourceRange FailSpan, bool Hard = false) -> bool
        {
            OutFail.Failure = (Hard || !IsSfinaeContext) ? DeductionFailureKind::HardError : DeductionFailureKind::SfinaeRejected;
            if (!IsSfinaeContext && !Hard)
            {
                const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Skeleton.TemplateDef);
                const std::string_view Sym = Hdr && Hdr->Name != core::NAME_None ? core::NamePool::instance().text(Hdr->Name) : "<template>";
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(Source, FailSpan, Sym, Msg);
            }
            return false;
        };

        bool SeenNamed = false;
        std::size_t PosIdx = FirstExplicit;
        std::vector<hir::GenericArg> PackAccum;
        std::optional<std::size_t> PackParamIndex;
        for (std::size_t I = FirstExplicit; I < Skeleton.Params.size(); ++I)
        {
            if (Skeleton.Params[I].IsPack)
            {
                PackParamIndex = I;
                break;
            }
        }

        for (const ExpandedExplicitArg& Arg : FlatArgs)
        {
            std::size_t TargetIdx = 0U;
            if (Arg.Label.has_value())
            {
                SeenNamed = true;
                const auto Found = findParamIndex(Skeleton, *Arg.Label);
                if (!Found.has_value() || *Found < FirstExplicit)
                {
                    return Fail("unknown template parameter '" + std::string(core::NamePool::instance().text(*Arg.Label)) + "'", Arg.Span);
                }
                if (Skeleton.Params[*Found].IsPack)
                {
                    return Fail("template parameter pack cannot be bound by name", Arg.Span);
                }
                TargetIdx = *Found;
                if (Slots[TargetIdx].Explicit)
                {
                    return Fail("duplicate explicit template argument", Arg.Span);
                }
            }
            else
            {
                if (SeenNamed)
                {
                    return Fail("positional template argument cannot follow a named argument", Arg.Span);
                }
                if (PosIdx >= Skeleton.Params.size())
                {
                    if (PackParamIndex.has_value())
                    {
                        TargetIdx = *PackParamIndex;
                    }
                    else
                    {
                        return Fail("too many explicit template arguments", Arg.Span);
                    }
                }
                else
                {
                    TargetIdx = PosIdx;
                    if (!Skeleton.Params[TargetIdx].IsPack)
                    {
                        ++PosIdx;
                    }
                }
            }

            const TemplateParamDesc& Param = Skeleton.Params[TargetIdx];
            std::optional<hir::GenericArg> BoundArg;
            if (Arg.Prebound.has_value())
            {
                if (Param.IsTypeParam != Arg.Prebound->isType())
                {
                    return Fail("template argument kind mismatch", Arg.Span);
                }
                BoundArg = *Arg.Prebound;
            }
            else
            {
                // Evaluate the argument value in CallScope, while resolving dependent value-parameter type annotations in the template substitution scope containing earlier bound parameters.
                const ScopeId ValueTypeScope = (!Param.IsTypeParam && !Param.ResolvedValueParamType.valid() && Param.ValueParamTypeAst != nullptr) ? buildSubstScope(Skeleton, Slots) : ScopeId{};
                bool HardErr = false;
                BoundArg = evaluateSingleExplicitArg(Param, Arg.Expr, CallScope, ValueTypeScope, Source, Arg.Span, IsSfinaeContext, HardErr);
                if (!BoundArg.has_value())
                {
                    return Fail("failed to evaluate explicit template argument", Arg.Span, HardErr);
                }
            }

            if (Param.IsPack)
            {
                PackAccum.push_back(*BoundArg);
                PackLocked = true;
            }
            else
            {
                Slots[TargetIdx].Bound = *BoundArg;
                Slots[TargetIdx].Explicit = true;
            }
        }

        if (PackLocked && PackParamIndex.has_value())
        {
            // Persist pack element storage in TypeTable's MonomorphKey arena via a temporary interning vector (final key interning copies it cleanly!).
            const auto SpanCopy = Session.hirArena().copySlice<hir::GenericArg>(PackAccum);
            Slots[*PackParamIndex].Bound = hir::GenericArg::makePack(SpanCopy);
            Slots[*PackParamIndex].Explicit = true;
        }
        static_cast<void>(Span);
        return true;
    }

    bool GenericDeducer::unifyPatternWithType(const TemplateSkeleton& Skeleton, const ast::TypeNode* Pattern, hir::TypeId Concrete, bool IsCallArgPosition, bool AllowConstPtrRelax, std::vector<ParamSlot>& Slots, bool PackLocked, ScopeId CallScope, core::SourceId Source, core::SourceRange Span)
    {
        INK_RETURN_IF(Pattern == nullptr || !Concrete.valid() || Concrete == Session.typeTable().builtinError(), false);
        const auto& TypesTable = Session.typeTable();
        const auto& ConcreteInfo = TypesTable.get(Concrete);

        // Unwrap ParenType only when it wraps a plain type syntax (not a call/computed expr).
        if (const auto* Paren = ast::dynCast<ast::ParenType>(Pattern))
        {
            if (Paren->Suffixes.empty() && Paren->TailSegments.empty())
            {
                if (const auto* Inner = typeSyntaxFromExpr(Session.syntheticAstContext(), Paren->Inner))
                {
                    return unifyPatternWithType(Skeleton, Inner, Concrete, IsCallArgPosition, AllowConstPtrRelax, Slots, PackLocked, CallScope, Source, Span);
                }
            }
            // Non-deduced computed type expression `(chooseType(T))`.
            return true;
        }

        if (const auto* PtrPat = ast::dynCast<ast::PointerType>(Pattern))
        {
            if (ConcreteInfo.Kind == hir::SemTypeKind::UntypedNullptr)
            {
                return true;
            }
            INK_RETURN_IF(ConcreteInfo.Kind != hir::SemTypeKind::Pointer, false);
            // Allow *U -> *const T relaxation only when allowed.
            if (!PtrPat->IsConst && ConcreteInfo.IsConstQual)
            {
                return false;
            }
            if (PtrPat->IsConst && !ConcreteInfo.IsConstQual && !AllowConstPtrRelax)
            {
                return false;
            }
            // Check base/interface Holder[...] search for pointer patterns!
            if (const auto* NamedInner = ast::dynCast<ast::NamedType>(PtrPat->Inner); NamedInner != nullptr && NamedInner->Segments.size() == 1U && !NamedInner->Segments[0].Suffixes.empty() && NamedInner->Segments[0].name() != nullptr && NamedInner->Segments[0].name()->isIdentifier())
            {
                const core::Name Head = NamedInner->Segments[0].name()->identifier();
                const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Skeleton.DefinitionScope, Head, {}, 0U));
                if (Lookup && Lookup->Kind == LookupOutcomeKind::Decls && !Lookup->Decls.empty())
                {
                    const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Lookup->Decls.front());
                    if (Hdr != nullptr && Hdr->IsTemplate && Hdr->Kind != SemDeclKind::TypeAlias)
                    {
                        const auto UniqueMatch = findUniqueMatchingBaseOrInterface(Session, ConcreteInfo.ElementType, Hdr->Def);
                        if (UniqueMatch.has_value())
                        {
                            return unifyPatternWithType(Skeleton, PtrPat->Inner, *UniqueMatch, false, false, Slots, PackLocked, CallScope, Source, Span);
                        }
                        return false;
                    }
                }
            }
            return unifyPatternWithType(Skeleton, PtrPat->Inner, ConcreteInfo.ElementType, false, false, Slots, PackLocked, CallScope, Source, Span);
        }

        if (const auto* RefPat = ast::dynCast<ast::ReferenceType>(Pattern))
        {
            hir::TypeId EffectiveConcrete = Concrete;
            if (ConcreteInfo.Kind == hir::SemTypeKind::Reference)
            {
                if (!RefPat->IsConst && ConcreteInfo.IsConstQual)
                {
                    return false;
                }
                EffectiveConcrete = ConcreteInfo.ElementType;
            }
            else if (!IsCallArgPosition)
            {
                return false;
            }
            // Check base/interface Holder[...] search for reference patterns!
            if (const auto* NamedInner = ast::dynCast<ast::NamedType>(RefPat->Inner); NamedInner != nullptr && NamedInner->Segments.size() == 1U && !NamedInner->Segments[0].Suffixes.empty() && NamedInner->Segments[0].name() != nullptr && NamedInner->Segments[0].name()->isIdentifier())
            {
                const core::Name Head = NamedInner->Segments[0].name()->identifier();
                const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Skeleton.DefinitionScope, Head, {}, 0U));
                if (Lookup && Lookup->Kind == LookupOutcomeKind::Decls && !Lookup->Decls.empty())
                {
                    const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Lookup->Decls.front());
                    if (Hdr != nullptr && Hdr->IsTemplate && Hdr->Kind != SemDeclKind::TypeAlias)
                    {
                        const auto UniqueMatch = findUniqueMatchingBaseOrInterface(Session, EffectiveConcrete, Hdr->Def);
                        if (UniqueMatch.has_value())
                        {
                            return unifyPatternWithType(Skeleton, RefPat->Inner, *UniqueMatch, false, false, Slots, PackLocked, CallScope, Source, Span);
                        }
                        return false;
                    }
                }
            }
            return unifyPatternWithType(Skeleton, RefPat->Inner, EffectiveConcrete, IsCallArgPosition, AllowConstPtrRelax, Slots, PackLocked, CallScope, Source, Span);
        }

        if (const auto* FnPat = ast::dynCast<ast::FuncType>(Pattern))
        {
            const bool ClosureMatchesFunc = ConcreteInfo.Kind == hir::SemTypeKind::Closure && FnPat->Spelling == ast::FuncTypeSpelling::Func;
            INK_RETURN_IF((ConcreteInfo.Kind != hir::SemTypeKind::Function && !ClosureMatchesFunc) || ConcreteInfo.FuncSig == nullptr, false);
            const auto& ConcreteSig = *ConcreteInfo.FuncSig;
            INK_RETURN_IF(!ClosureMatchesFunc && FnPat->Spelling != ConcreteSig.Spelling, false);
            INK_RETURN_IF(FnPat->HasCVariadic != ConcreteSig.IsCVariadic, false);
            // ABI check.
            hir::AbiKind PatAbi = hir::AbiKind::Ink;
            if (!FnPat->Attributes.empty())
            {
                const auto Summary = Services.Attributes.readFunctionTypeAttributes(*FnPat, Skeleton.DefinitionScope, Source);
                INK_RETURN_IF(!Summary, false);
                PatAbi = Summary->Abi;
            }
            INK_RETURN_IF(PatAbi != ConcreteSig.Abi, false);

            // Match param list (supporting 0 or 1 pack expansion!).
            std::optional<std::size_t> PackIdx;
            std::size_t PackCount = 0U;
            for (std::size_t I = 0U; I < FnPat->Params.size(); ++I)
            {
                if (FnPat->Params[I].IsPackExpansion)
                {
                    PackIdx = I;
                    ++PackCount;
                }
            }
            if (PackCount == 0U)
            {
                INK_RETURN_IF(FnPat->Params.size() != ConcreteSig.Params.size(), false);
                for (std::size_t I = 0U; I < FnPat->Params.size(); ++I)
                {
                    INK_RETURN_IF(!unifyPatternWithType(Skeleton, FnPat->Params[I].Type, ConcreteSig.Params[I].Type, false, false, Slots, PackLocked, CallScope, Source, Span), false);
                }
            }
            else if (PackCount == 1U)
            {
                const std::size_t PrefixLen = *PackIdx;
                const std::size_t SuffixLen = FnPat->Params.size() - 1U - PrefixLen;
                INK_RETURN_IF(ConcreteSig.Params.size() < PrefixLen + SuffixLen, false);
                for (std::size_t I = 0U; I < PrefixLen; ++I)
                {
                    INK_RETURN_IF(!unifyPatternWithType(Skeleton, FnPat->Params[I].Type, ConcreteSig.Params[I].Type, false, false, Slots, PackLocked, CallScope, Source, Span), false);
                }
                const std::size_t MidLen = ConcreteSig.Params.size() - PrefixLen - SuffixLen;
                const ast::TypeNode* PackElemPat = FnPat->Params[*PackIdx].Type;
                if (const auto* NamedPack = ast::dynCast<ast::NamedType>(PackElemPat); NamedPack != nullptr && NamedPack->Segments.size() == 1U && NamedPack->Segments[0].Suffixes.empty() && NamedPack->Segments[0].name() != nullptr && NamedPack->Segments[0].name()->isIdentifier())
                {
                    if (const auto PIdx = findParamIndex(Skeleton, NamedPack->Segments[0].name()->identifier()); PIdx.has_value() && Skeleton.Params[*PIdx].IsPack)
                    {
                        if (!PackLocked && !Slots[*PIdx].Explicit)
                        {
                            std::vector<hir::GenericArg> DeducedPack;
                            DeducedPack.reserve(MidLen);
                            for (std::size_t M = 0U; M < MidLen; ++M)
                            {
                                DeducedPack.push_back(hir::GenericArg::makeType(ConcreteSig.Params[PrefixLen + M].Type));
                            }
                            const auto NewPack = hir::GenericArg::makePack(Session.hirArena().copySlice<hir::GenericArg>(DeducedPack));
                            if (Slots[*PIdx].Bound.has_value() && *Slots[*PIdx].Bound != NewPack)
                            {
                                Slots[*PIdx].Conflict = true;
                                return false;
                            }
                            Slots[*PIdx].Bound = NewPack;
                        }
                    }
                }
                for (std::size_t I = 0U; I < SuffixLen; ++I)
                {
                    INK_RETURN_IF(!unifyPatternWithType(Skeleton, FnPat->Params[PrefixLen + 1U + I].Type, ConcreteSig.Params[PrefixLen + MidLen + I].Type, false, false, Slots, PackLocked, CallScope, Source, Span), false);
                }
            }
            return unifyPatternWithType(Skeleton, FnPat->ReturnType, ConcreteSig.ReturnType, false, false, Slots, PackLocked, CallScope, Source, Span);
        }

        const auto* Named = ast::dynCast<ast::NamedType>(Pattern);
        INK_RETURN_IF(Named == nullptr || Named->Segments.empty(), true);

        // Non-deduced associated type `T.Item` or pack index `Ts...[0]`.
        if (Named->Segments.size() > 1U && Named->Segments[0].name() != nullptr && Named->Segments[0].name()->isIdentifier() && findParamIndex(Skeleton, Named->Segments[0].name()->identifier()).has_value())
        {
            return true;
        }
        if (Named->Segments.size() == 1U && Named->Segments[0].Suffixes.size() == 1U && Named->Segments[0].Suffixes[0].packIndex() != nullptr)
        {
            return true;
        }

        const auto& Leaf = Named->Segments.back();
        INK_RETURN_IF(Leaf.name() == nullptr || !Leaf.name()->isIdentifier(), true);
        const core::Name LeafName = Leaf.name()->identifier();
        const std::string_view LeafText = core::NamePool::instance().text(LeafName);

        // Contextual Self match when deducing outer type/extend arguments from a member method (`static func unwrap(w: Self) -> T`).
        if (Named->Segments.size() == 1U && Leaf.Suffixes.empty() && LeafText == "Self" && ast::isa<ast::FuncDecl>(Skeleton.AstDecl))
        {
            if (const SemDeclHeader* DefHdr = Session.findLoadedDeclHeader(Skeleton.TemplateDef); DefHdr != nullptr)
            {
                const bool IsNominal = DefHdr->Kind == SemDeclKind::Struct || DefHdr->Kind == SemDeclKind::Class || DefHdr->Kind == SemDeclKind::Union || DefHdr->Kind == SemDeclKind::Enum || DefHdr->Kind == SemDeclKind::Interface;
                if (IsNominal)
                {
                    INK_RETURN_IF(ConcreteInfo.Kind != hir::SemTypeKind::NominalInstance || ConcreteInfo.NominalDef != DefHdr->Def || ConcreteInfo.InstanceKey == nullptr, false);
                    const auto OwnerSkelRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(DefHdr->Def));
                    const std::size_t OwnerParamCount = (OwnerSkelRes && *OwnerSkelRes != nullptr) ? (*OwnerSkelRes)->Params.size() : Skeleton.Params.size();
                    INK_RETURN_IF(OwnerParamCount > Slots.size() || ConcreteInfo.InstanceKey->CanonicalArgs.size() != OwnerParamCount, false);
                    for (std::size_t I = 0U; I < OwnerParamCount; ++I)
                    {
                        const hir::GenericArg& ArgVal = ConcreteInfo.InstanceKey->CanonicalArgs[I];
                        if (Slots[I].Bound.has_value())
                        {
                            if (*Slots[I].Bound != ArgVal)
                            {
                                Slots[I].Conflict = true;
                                return false;
                            }
                        }
                        else
                        {
                            Slots[I].Bound = ArgVal;
                        }
                    }
                    return true;
                }
                if (DefHdr->Kind == SemDeclKind::Extend)
                {
                    if (const ValidatedExtend* ValidExt = Session.findValidatedExtend(DefHdr->Def); ValidExt != nullptr && ValidExt->TargetPattern != nullptr)
                    {
                        return unifyPatternWithType(Skeleton, ValidExt->TargetPattern, Concrete, IsCallArgPosition, AllowConstPtrRelax, Slots, PackLocked, CallScope, Source, Span);
                    }
                }
            }
        }

        // Direct template type parameter match: `T`!
        if (Named->Segments.size() == 1U && Leaf.Suffixes.empty())
        {
            if (const auto PIdx = findParamIndex(Skeleton, LeafName); PIdx.has_value() && Skeleton.Params[*PIdx].IsTypeParam && !Skeleton.Params[*PIdx].IsPack)
            {
                auto& Slot = Slots[*PIdx];
                if (ConcreteInfo.Kind == hir::SemTypeKind::UntypedNullptr)
                {
                    // Isolated nullptr provides no deduction info.
                    return true;
                }
                if (ConcreteInfo.Kind == hir::SemTypeKind::ComptimeInt)
                {
                    if (Slot.HasUntypedFloat)
                    {
                        Slot.Conflict = true;
                        return false;
                    }
                    Slot.HasUntypedInt = true;
                    if (Slot.Bound.has_value() && Slot.Bound->isType())
                    {
                        if (!hir::isIntegerType(TypesTable.get(Slot.Bound->typeArg())))
                        {
                            Slot.Conflict = true;
                            return false;
                        }
                    }
                    return true;
                }
                if (ConcreteInfo.Kind == hir::SemTypeKind::ComptimeFloat)
                {
                    if (Slot.HasUntypedInt)
                    {
                        Slot.Conflict = true;
                        return false;
                    }
                    Slot.HasUntypedFloat = true;
                    if (Slot.Bound.has_value() && Slot.Bound->isType())
                    {
                        if (!hir::isFloatType(TypesTable.get(Slot.Bound->typeArg())))
                        {
                            Slot.Conflict = true;
                            return false;
                        }
                    }
                    return true;
                }
                if (Slot.HasUntypedInt && !hir::isIntegerType(ConcreteInfo))
                {
                    Slot.Conflict = true;
                    return false;
                }
                if (Slot.HasUntypedFloat && !hir::isFloatType(ConcreteInfo))
                {
                    Slot.Conflict = true;
                    return false;
                }
                if (Slot.Bound.has_value())
                {
                    if (!Slot.Bound->isType() || Slot.Bound->typeArg() != Concrete)
                    {
                        Slot.Conflict = true;
                        return false;
                    }
                    return true;
                }
                Slot.Bound = hir::GenericArg::makeType(Concrete);
                return true;
            }
        }

        // Builtin type constructors: array[T, N], slice[T], mut_slice[T], tuple[A, Ts..., B].
        if (Named->Segments.size() == 1U && Leaf.Suffixes.size() == 1U && Leaf.Suffixes[0].genericArgs() != nullptr)
        {
            const auto& PatArgs = *Leaf.Suffixes[0].genericArgs();
            if (const auto Ctor = builtinConstructor(LeafText); Ctor.has_value())
            {
                if (*Ctor == BuiltinTypeConstructor::Array)
                {
                    INK_RETURN_IF(ConcreteInfo.Kind != hir::SemTypeKind::Array || PatArgs.size() != 2U, false);
                    const auto* ElemPat = typeSyntaxFromExpr(Session.syntheticAstContext(), PatArgs[0].Value);
                    INK_RETURN_IF(!unifyPatternWithType(Skeleton, ElemPat, ConcreteInfo.ElementType, false, false, Slots, PackLocked, CallScope, Source, Span), false);
                    // Match value param N if Count expr is a bare template value param identifier.
                    const ast::Expr* CountExpr = PatArgs[1].Value;
                    while (const auto* P = ast::dynCast<ast::ParenExpr>(CountExpr))
                    {
                        CountExpr = P->Inner;
                    }
                    if (const auto* CountId = ast::dynCast<ast::IdentifierExpr>(CountExpr))
                    {
                        if (const auto PIdx = findParamIndex(Skeleton, CountId->Name); PIdx.has_value() && !Skeleton.Params[*PIdx].IsTypeParam && !Skeleton.Params[*PIdx].IsPack)
                        {
                            hir::TypeId ValType = Skeleton.Params[*PIdx].ResolvedValueParamType;
                            if (!ValType.valid() && Skeleton.Params[*PIdx].ValueParamTypeAst != nullptr)
                            {
                                const ScopeId TypeScope = buildSubstScope(Skeleton, Slots);
                                ValType = Types.resolveTypeNode(Skeleton.Params[*PIdx].ValueParamTypeAst, TypeScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
                            }
                            if (!ValType.valid() || ValType == TypesTable.builtinError())
                            {
                                ValType = TypesTable.builtinSizeInt(hir::Signedness::Unsigned);
                            }
                            const auto& ValTypeInfo = TypesTable.get(ValType);
                            INK_RETURN_IF(!hir::isIntegerType(ValTypeInfo), false);
                            const std::uint32_t BitWidth = (ValTypeInfo.Kind == hir::SemTypeKind::ISize || ValTypeInfo.Kind == hir::SemTypeKind::USize) ? static_cast<std::uint32_t>(Session.target().pointerWidth()) : static_cast<std::uint32_t>(ValTypeInfo.BitWidth);
                            const bool IsSigned = ValTypeInfo.Kind == hir::SemTypeKind::Int || ValTypeInfo.Kind == hir::SemTypeKind::ISize;
                            std::optional<ComptimeValue> BuiltVal;
                            if (IsSigned)
                            {
                                if (ConcreteInfo.ArrayCount <= static_cast<std::uint64_t>(INT64_MAX))
                                {
                                    if (const auto Bits = core::IntegerBits::fromSigned(BitWidth, static_cast<std::int64_t>(ConcreteInfo.ArrayCount)))
                                    {
                                        BuiltVal = ComptimeValue::makeSignedInt(ValType, *Bits);
                                    }
                                }
                            }
                            else
                            {
                                if (const auto Bits = core::IntegerBits::fromUnsigned(BitWidth, ConcreteInfo.ArrayCount))
                                {
                                    BuiltVal = ComptimeValue::makeUnsignedInt(ValType, *Bits);
                                }
                            }
                            INK_RETURN_IF(!BuiltVal.has_value(), false);
                            const auto ValArg = Session.constValPool().internValueArgument(TypesTable, std::move(*BuiltVal));
                            INK_RETURN_IF(!ValArg.has_value(), false);
                            if (Slots[*PIdx].Bound.has_value() && *Slots[*PIdx].Bound != *ValArg)
                            {
                                Slots[*PIdx].Conflict = true;
                                return false;
                            }
                            Slots[*PIdx].Bound = *ValArg;
                        }
                    }
                    return true;
                }
                if (*Ctor == BuiltinTypeConstructor::Slice || *Ctor == BuiltinTypeConstructor::MutSlice)
                {
                    const bool WantConst = *Ctor == BuiltinTypeConstructor::Slice;
                    INK_RETURN_IF(ConcreteInfo.Kind != hir::SemTypeKind::Slice || PatArgs.size() != 1U, false);
                    if (!WantConst && ConcreteInfo.IsConstQual)
                    {
                        return false;
                    }
                    if (WantConst && !ConcreteInfo.IsConstQual && !AllowConstPtrRelax)
                    {
                        return false;
                    }
                    const auto* ElemPat = typeSyntaxFromExpr(Session.syntheticAstContext(), PatArgs[0].Value);
                    return unifyPatternWithType(Skeleton, ElemPat, ConcreteInfo.ElementType, false, false, Slots, PackLocked, CallScope, Source, Span);
                }
                if (*Ctor == BuiltinTypeConstructor::Tuple)
                {
                    INK_RETURN_IF(ConcreteInfo.Kind != hir::SemTypeKind::Tuple, false);
                    std::optional<std::size_t> PackIdx;
                    std::size_t PackCount = 0U;
                    for (std::size_t I = 0U; I < PatArgs.size(); ++I)
                    {
                        if (PatArgs[I].IsPackExpansion)
                        {
                            PackIdx = I;
                            ++PackCount;
                        }
                    }
                    if (PackCount > 1U)
                    {
                        // Non-deduced flat list with multiple pack expansions.
                        return true;
                    }
                    if (PackCount == 0U)
                    {
                        INK_RETURN_IF(PatArgs.size() != ConcreteInfo.TupleElements.size(), false);
                        for (std::size_t I = 0U; I < PatArgs.size(); ++I)
                        {
                            const auto* ElemPat = typeSyntaxFromExpr(Session.syntheticAstContext(), PatArgs[I].Value);
                            INK_RETURN_IF(!unifyPatternWithType(Skeleton, ElemPat, ConcreteInfo.TupleElements[I], false, false, Slots, PackLocked, CallScope, Source, Span), false);
                        }
                        return true;
                    }
                    const std::size_t PrefixLen = *PackIdx;
                    const std::size_t SuffixLen = PatArgs.size() - 1U - PrefixLen;
                    INK_RETURN_IF(ConcreteInfo.TupleElements.size() < PrefixLen + SuffixLen, false);
                    for (std::size_t I = 0U; I < PrefixLen; ++I)
                    {
                        const auto* ElemPat = typeSyntaxFromExpr(Session.syntheticAstContext(), PatArgs[I].Value);
                        INK_RETURN_IF(!unifyPatternWithType(Skeleton, ElemPat, ConcreteInfo.TupleElements[I], false, false, Slots, PackLocked, CallScope, Source, Span), false);
                    }
                    const std::size_t MidLen = ConcreteInfo.TupleElements.size() - PrefixLen - SuffixLen;
                    const ast::Expr* PackExpr = PatArgs[*PackIdx].Value;
                    while (const auto* P = ast::dynCast<ast::ParenExpr>(PackExpr))
                    {
                        PackExpr = P->Inner;
                    }
                    if (const auto* PackId = ast::dynCast<ast::IdentifierExpr>(PackExpr))
                    {
                        if (const auto PIdx = findParamIndex(Skeleton, PackId->Name); PIdx.has_value() && Skeleton.Params[*PIdx].IsPack)
                        {
                            if (!PackLocked && !Slots[*PIdx].Explicit)
                            {
                                std::vector<hir::GenericArg> Deduced;
                                Deduced.reserve(MidLen);
                                for (std::size_t M = 0U; M < MidLen; ++M)
                                {
                                    Deduced.push_back(hir::GenericArg::makeType(ConcreteInfo.TupleElements[PrefixLen + M]));
                                }
                                const auto NewPack = hir::GenericArg::makePack(Session.hirArena().copySlice<hir::GenericArg>(Deduced));
                                if (Slots[*PIdx].Bound.has_value() && *Slots[*PIdx].Bound != NewPack)
                                {
                                    Slots[*PIdx].Conflict = true;
                                    return false;
                                }
                                Slots[*PIdx].Bound = NewPack;
                            }
                        }
                    }
                    for (std::size_t I = 0U; I < SuffixLen; ++I)
                    {
                        const auto* ElemPat = typeSyntaxFromExpr(Session.syntheticAstContext(), PatArgs[PrefixLen + 1U + I].Value);
                        INK_RETURN_IF(!unifyPatternWithType(Skeleton, ElemPat, ConcreteInfo.TupleElements[PrefixLen + MidLen + I], false, false, Slots, PackLocked, CallScope, Source, Span), false);
                    }
                    return true;
                }
            }
        }

        // Resolve named template declaration in Skeleton's definition scope (for transparent generic `using` alias or generic nominal `Box[T]`).
        if (Named->Segments.size() == 1U && Leaf.Suffixes.size() == 1U && Leaf.Suffixes[0].genericArgs() != nullptr)
        {
            const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Skeleton.DefinitionScope, LeafName, {}, 0U));
            if (Lookup && Lookup->Kind == LookupOutcomeKind::Decls && !Lookup->Decls.empty())
            {
                const SemDeclHeader* TargetHdr = Session.findLoadedDeclHeader(Lookup->Decls.front());
                const auto& PatArgs = *Leaf.Suffixes[0].genericArgs();
                if (TargetHdr != nullptr && TargetHdr->Kind == SemDeclKind::TypeAlias && TargetHdr->IsTemplate)
                {
                    const auto AliasSkelRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(TargetHdr->Def));
                    if (const auto* AliasSkel = AliasSkelRes ? *AliasSkelRes : nullptr; AliasSkel != nullptr && TargetHdr->AstDecl != nullptr)
                    {
                        const auto* AliasAst = ast::cast<ast::TypeAliasDecl>(TargetHdr->AstDecl);
                        std::unordered_map<core::Name, const ast::Expr*> SubstMap;
                        for (std::size_t I = 0U; I < AliasSkel->Params.size() && I < PatArgs.size(); ++I)
                        {
                            SubstMap[AliasSkel->Params[I].Name] = PatArgs[I].Value;
                        }
                        if (const auto* RhsType = typeSyntaxFromExpr(Session.syntheticAstContext(), AliasAst->AliasedExpr))
                        {
                            const auto* ExpandedRhs = substituteTypePattern(Session.syntheticAstContext(), RhsType, SubstMap);
                            return unifyPatternWithType(Skeleton, ExpandedRhs, Concrete, IsCallArgPosition, AllowConstPtrRelax, Slots, PackLocked, CallScope, Source, Span);
                        }
                    }
                }
                else if (TargetHdr != nullptr && TargetHdr->IsTemplate)
                {
                    INK_RETURN_IF(ConcreteInfo.Kind != hir::SemTypeKind::NominalInstance || ConcreteInfo.NominalDef != TargetHdr->Def || ConcreteInfo.InstanceKey == nullptr, false);
                    std::vector<hir::GenericArg> FlatConcrete;
                    for (const hir::GenericArg& CArg : ConcreteInfo.InstanceKey->CanonicalArgs)
                    {
                        if (CArg.isPack())
                        {
                            for (const hir::GenericArg& Elem : CArg.packElements())
                            {
                                FlatConcrete.push_back(Elem);
                            }
                        }
                        else
                        {
                            FlatConcrete.push_back(CArg);
                        }
                    }

                    const auto MatchSingleArg = [&](const ast::GenericArg& PatArg, const hir::GenericArg& ConcreteArg) -> bool
                    {
                        if (ConcreteArg.isType())
                        {
                            const auto* SubPat = typeSyntaxFromExpr(Session.syntheticAstContext(), PatArg.Value);
                            return unifyPatternWithType(Skeleton, SubPat, ConcreteArg.typeArg(), false, false, Slots, PackLocked, CallScope, Source, Span);
                        }
                        if (ConcreteArg.isValue())
                        {
                            const ast::Expr* ValExpr = PatArg.Value;
                            while (const auto* P = ast::dynCast<ast::ParenExpr>(ValExpr))
                            {
                                ValExpr = P->Inner;
                            }
                            if (const auto* Id = ast::dynCast<ast::IdentifierExpr>(ValExpr))
                            {
                                if (const auto PIdx = findParamIndex(Skeleton, Id->Name); PIdx.has_value() && !Skeleton.Params[*PIdx].IsTypeParam && !Skeleton.Params[*PIdx].IsPack)
                                {
                                    if (Slots[*PIdx].Bound.has_value() && *Slots[*PIdx].Bound != ConcreteArg)
                                    {
                                        Slots[*PIdx].Conflict = true;
                                        return false;
                                    }
                                    Slots[*PIdx].Bound = ConcreteArg;
                                }
                            }
                        }
                        return true;
                    };

                    std::optional<std::size_t> PackIdx;
                    std::size_t PackCount = 0U;
                    for (std::size_t I = 0U; I < PatArgs.size(); ++I)
                    {
                        if (PatArgs[I].IsPackExpansion)
                        {
                            PackIdx = I;
                            ++PackCount;
                        }
                    }
                    if (PackCount > 1U)
                    {
                        return true;
                    }
                    if (PackCount == 0U)
                    {
                        const std::size_t Count = std::min(PatArgs.size(), FlatConcrete.size());
                        for (std::size_t I = 0U; I < Count; ++I)
                        {
                            INK_RETURN_IF(!MatchSingleArg(PatArgs[I], FlatConcrete[I]), false);
                        }
                        return true;
                    }
                    const std::size_t PrefixLen = *PackIdx;
                    const std::size_t SuffixLen = PatArgs.size() - 1U - PrefixLen;
                    INK_RETURN_IF(FlatConcrete.size() < PrefixLen + SuffixLen, false);
                    for (std::size_t I = 0U; I < PrefixLen; ++I)
                    {
                        INK_RETURN_IF(!MatchSingleArg(PatArgs[I], FlatConcrete[I]), false);
                    }
                    const std::size_t MidLen = FlatConcrete.size() - PrefixLen - SuffixLen;
                    const ast::Expr* PackExpr = PatArgs[*PackIdx].Value;
                    while (const auto* P = ast::dynCast<ast::ParenExpr>(PackExpr))
                    {
                        PackExpr = P->Inner;
                    }
                    if (const auto* PackId = ast::dynCast<ast::IdentifierExpr>(PackExpr))
                    {
                        if (const auto PIdx = findParamIndex(Skeleton, PackId->Name); PIdx.has_value() && Skeleton.Params[*PIdx].IsPack)
                        {
                            if (!PackLocked && !Slots[*PIdx].Explicit)
                            {
                                std::vector<hir::GenericArg> Deduced;
                                Deduced.reserve(MidLen);
                                for (std::size_t M = 0U; M < MidLen; ++M)
                                {
                                    const auto& Elem = FlatConcrete[PrefixLen + M];
                                    if (Skeleton.Params[*PIdx].IsTypeParam != Elem.isType())
                                    {
                                        return false;
                                    }
                                    Deduced.push_back(Elem);
                                }
                                const auto NewPack = hir::GenericArg::makePack(Session.hirArena().copySlice<hir::GenericArg>(Deduced));
                                if (Slots[*PIdx].Bound.has_value() && *Slots[*PIdx].Bound != NewPack)
                                {
                                    Slots[*PIdx].Conflict = true;
                                    return false;
                                }
                                Slots[*PIdx].Bound = NewPack;
                            }
                        }
                    }
                    for (std::size_t I = 0U; I < SuffixLen; ++I)
                    {
                        INK_RETURN_IF(!MatchSingleArg(PatArgs[PrefixLen + 1U + I], FlatConcrete[PrefixLen + MidLen + I]), false);
                    }
                    return true;
                }
            }
        }

        // Non-template named type: no template params deduced here (checked after substitution).
        return true;
    }

    bool GenericDeducer::fillEmptyPackAndDefaults(const TemplateSkeleton& Skeleton, bool HasExplicitGenericArgs, std::vector<ParamSlot>& Slots, bool IsSfinaeContext, core::SourceId Source, core::SourceRange Span, DeductionResult& OutFail, const hir::MonomorphKey* HostInstance)
    {
        // Finalize untyped numeric-only deductions to default types (i64 / f64).
        for (std::size_t I = 0U; I < Skeleton.Params.size(); ++I)
        {
            if (Slots[I].Conflict)
            {
                OutFail.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                return false;
            }
            if (!Slots[I].Bound.has_value() && Skeleton.Params[I].IsTypeParam && !Skeleton.Params[I].IsPack)
            {
                if (Slots[I].HasUntypedInt)
                {
                    Slots[I].Bound = hir::GenericArg::makeType(Session.typeTable().builtinInt(64U, hir::Signedness::Signed));
                }
                else if (Slots[I].HasUntypedFloat)
                {
                    Slots[I].Bound = hir::GenericArg::makeType(hir::TypeTable::builtin(hir::BuiltinType::F64));
                }
            }
        }

        // Step 3: Fill unbound trailing pack with empty pack ONLY if HasExplicitGenericArgs == true.
        if (HasExplicitGenericArgs)
        {
            for (std::size_t I = 0U; I < Skeleton.Params.size(); ++I)
            {
                if (Skeleton.Params[I].IsPack && !Slots[I].Bound.has_value() && !Slots[I].Conflict)
                {
                    Slots[I].Bound = hir::GenericArg::makePack({});
                }
            }
        }

        // Step 4: Evaluate default template arguments left-to-right in their own independent SyntaxRoot!
        for (std::size_t I = 0U; I < Skeleton.Params.size(); ++I)
        {
            const TemplateParamDesc& Param = Skeleton.Params[I];
            if (Slots[I].Bound.has_value() || Param.IsPack || !Param.HasDefault || Param.DefaultArgAst == nullptr)
            {
                continue;
            }
            const ScopeId EvalScope = buildSubstScope(Skeleton, Slots, HostInstance);
            Session.nameResolver().scope(EvalScope).ActiveSyntaxRoot = Param.DefaultArgSyntaxRoot;
            const LintSnapshotGuard Lint(Session.lintScopes(), Param.DefaultArgSyntaxRoot.Index < Skeleton.Phase1Bindings.Roots.size() ? Skeleton.Phase1Bindings.Roots[Param.DefaultArgSyntaxRoot.Index].InheritedAllowLintMask : 0U);
            bool HardErr = false;
            const auto Val = evaluateSingleExplicitArg(Param, Param.DefaultArgAst, EvalScope, EvalScope, Source, Param.Span, IsSfinaeContext, HardErr);
            if (!Val.has_value())
            {
                OutFail.Failure = (HardErr || !IsSfinaeContext) ? DeductionFailureKind::HardError : DeductionFailureKind::SfinaeRejected;
                return false;
            }
            Slots[I].Bound = *Val;
        }

        // Verify all params bound.
        for (std::size_t I = 0U; I < Skeleton.Params.size(); ++I)
        {
            if (!Slots[I].Bound.has_value())
            {
                OutFail.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                if (!IsSfinaeContext)
                {
                    const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Skeleton.TemplateDef);
                    const std::string_view Sym = Hdr && Hdr->Name != core::NAME_None ? core::NamePool::instance().text(Hdr->Name) : "<template>";
                    const std::string Msg = "could not deduce template parameter '" + std::string(core::NamePool::instance().text(Skeleton.Params[I].Name)) + "'";
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(Source, Span, Sym, Msg);
                }
                return false;
            }
        }
        return true;
    }

    bool GenericDeducer::finalizeAndCheckWhere(const TemplateSkeleton& Skeleton, std::vector<ParamSlot>& Slots, std::vector<hir::ForwardMode> ForwardModes, WhereCursor& Cursor, bool IsSfinaeContext, core::SourceId Source, core::SourceRange Span, DeductionResult& OutResult, const hir::MonomorphKey* HostInstance)
    {
        const ScopeId SubstScope = buildSubstScope(Skeleton, Slots, HostInstance);
        // Validate dependent value parameter types now that earlier params are bound.
        for (std::size_t I = 0U; I < Skeleton.Params.size(); ++I)
        {
            const TemplateParamDesc& Param = Skeleton.Params[I];
            if (Param.IsTypeParam || !Param.TypeIsDependent || Param.ValueParamTypeAst == nullptr)
            {
                continue;
            }
            std::optional<SfinaeDiagTrap> Trap;
            if (IsSfinaeContext)
            {
                Trap.emplace(Session.diagEmitter());
            }
            const hir::TypeId ExpectedTy = Types.resolveTypeNode(Param.ValueParamTypeAst, SubstScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
            if ((Trap && Trap->encounteredHardError()) || !ExpectedTy.valid() || ExpectedTy == Session.typeTable().builtinError())
            {
                OutResult.Failure = (Trap && !Trap->encounteredHardError()) ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                return false;
            }
            if (!TemplatePhase1Checker::isValidValueGenericParamType(Session, ExpectedTy))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidValueGenericType>(Source, Param.Span, formatTypeName(Session, ExpectedTy));
                OutResult.Failure = (Trap && !Trap->encounteredHardError()) ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                return false;
            }
        }

        // If this is a function template, verify substituted parameter types (including forward non-ref rule!) and return type inside SFINAE trap!
        if (const auto* FnAst = ast::dynCast<ast::FuncDecl>(Skeleton.AstDecl))
        {
            std::optional<SfinaeDiagTrap> Trap;
            if (IsSfinaeContext)
            {
                Trap.emplace(Session.diagEmitter());
            }
            const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Skeleton.TemplateDef);
            bool InComptime = Hdr != nullptr && Hdr->IsComptime;
            if (!InComptime && Hdr != nullptr && Hdr->OwnerDef.valid())
            {
                if (const auto OwnerNom = Session.typeTable().findNominal(Hdr->OwnerDef, HostInstance))
                {
                    InComptime = hir::hasTypeFlag(Session.typeTable().get(*OwnerNom).Flags, hir::TypeFlags::IsComptimeOnly);
                }
            }
            const PackLengthMap PacksMap = PackExpander::buildPackLengthMap(Session, SubstScope);
            for (const ast::Param& ParamNode : FnAst->Params.Params)
            {
                const auto* Normal = ParamNode.normal();
                if (Normal == nullptr || Normal->Type == nullptr)
                {
                    continue;
                }
                if (Normal->IsPack)
                {
                    std::vector<core::Name> PackNames;
                    std::size_t Len = 0U;
                    if (!Packs.collectParticipatingPacks(ParamNode, PacksMap, PackNames, Len, Source, ParamNode.Span))
                    {
                        OutResult.Failure = (Trap && !Trap->encounteredHardError()) ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                        return false;
                    }
                    for (std::size_t E = 0U; E < Len; ++E)
                    {
                        const ScopeId ElemScope = Session.nameResolver().createScope(SubstScope, Skeleton.OriginModule, ScopeKind::TemplateParams);
                        Session.nameResolver().scope(ElemScope).ActiveSkeleton = &Skeleton;
                        Session.nameResolver().scope(ElemScope).ActiveSyntaxRoot = SyntaxRootId{0U};
                        for (const core::Name PName : PackNames)
                        {
                            if (const hir::GenericArg* PackArg = findBoundPackArg(Session, SubstScope, PName); PackArg != nullptr && E < PackArg->packElements().size())
                            {
                                Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = PackArg->packElements()[E];
                            }
                        }
                        const hir::TypeId PTy = Types.resolveTypeNode(Normal->Type, ElemScope, {}, Normal->IsForward ? TypePositionKind::ForwardParam : TypePositionKind::ValueParam, nullptr, InComptime);
                        if (!PTy.valid() || PTy == Session.typeTable().builtinError() || (Normal->IsForward && Session.typeTable().get(PTy).Kind == hir::SemTypeKind::Reference))
                        {
                            if (Normal->IsForward && PTy.valid() && Session.typeTable().get(PTy).Kind == hir::SemTypeKind::Reference)
                            {
                                const std::string_view PName = Normal->Name.isIdentifier() ? core::NamePool::instance().text(Normal->Name.identifier()) : "_";
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidForwardParam>(Source, ParamNode.Span, PName);
                            }
                            OutResult.Failure = (Trap && !Trap->encounteredHardError()) ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                            return false;
                        }
                    }
                }
                else
                {
                    const hir::TypeId PTy = Types.resolveTypeNode(Normal->Type, SubstScope, {}, Normal->IsForward ? TypePositionKind::ForwardParam : TypePositionKind::ValueParam, nullptr, InComptime);
                    if (!PTy.valid() || PTy == Session.typeTable().builtinError() || (Normal->IsForward && Session.typeTable().get(PTy).Kind == hir::SemTypeKind::Reference))
                    {
                        if (Normal->IsForward && PTy.valid() && Session.typeTable().get(PTy).Kind == hir::SemTypeKind::Reference)
                        {
                            const std::string_view PName = Normal->Name.isIdentifier() ? core::NamePool::instance().text(Normal->Name.identifier()) : "_";
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidForwardParam>(Source, ParamNode.Span, PName);
                        }
                        OutResult.Failure = (Trap && !Trap->encounteredHardError()) ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                        return false;
                    }
                }
            }
            if (FnAst->ReturnType != nullptr)
            {
                const hir::TypeId RetTy = Types.resolveTypeNode(FnAst->ReturnType, SubstScope, {}, TypePositionKind::ReturnType, nullptr, InComptime);
                if (!RetTy.valid() || RetTy == Session.typeTable().builtinError() || (Trap && Trap->trappedSfinaeFailure()))
                {
                    OutResult.Failure = (Trap && !Trap->encounteredHardError()) ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return false;
                }
            }
            if (Trap && Trap->encounteredHardError())
            {
                OutResult.Failure = DeductionFailureKind::HardError;
                return false;
            }
            if (Trap && Trap->trappedSfinaeFailure())
            {
                OutResult.Failure = DeductionFailureKind::SfinaeRejected;
                return false;
            }
        }

        // Build CanonicalArgs vector.
        OutResult.CanonicalArgs.clear();
        OutResult.CanonicalArgs.reserve(Skeleton.Params.size());
        for (const auto& Slot : Slots)
        {
            OutResult.CanonicalArgs.push_back(*Slot.Bound);
        }
        OutResult.ForwardModes = std::move(ForwardModes);

        // Evaluate where clause starting from Cursor!
        hir::MonomorphKey TempKey;
        TempKey.TemplateDef = Skeleton.TemplateDef;
        TempKey.CanonicalArgs = OutResult.CanonicalArgs;
        TempKey.ForwardModes = OutResult.ForwardModes;
        bool HardWhereErr = false;
        const auto WhereRes = Where.evaluateWhereClause(Skeleton, TempKey, SubstScope, Cursor, IsSfinaeContext, HardWhereErr, Source, Span);
        if (!WhereRes.has_value())
        {
            OutResult.Wait = WhereRes.error();
            return false;
        }
        if (!*WhereRes)
        {
            if (HardWhereErr)
            {
                OutResult.Failure = DeductionFailureKind::HardError;
            }
            else if (IsSfinaeContext)
            {
                OutResult.Failure = DeductionFailureKind::SfinaeRejected;
            }
            else
            {
                const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Skeleton.TemplateDef);
                const std::string_view Sym = Hdr && Hdr->Name != core::NAME_None ? core::NamePool::instance().text(Hdr->Name) : "<template>";
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaWhereConstraintUnsatisfied>(Source, Span, Sym, "constraint evaluated to false");
                OutResult.Failure = DeductionFailureKind::HardError;
            }
            return false;
        }

        OutResult.Failure = DeductionFailureKind::None;
        return true;
    }

    DeductionResult GenericDeducer::deduceExplicitOnly(const TemplateSkeleton& Skeleton, std::span<const ast::GenericArg> ExplicitArgs, ScopeId UseScope, bool IsSfinaeContext, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        DeductionResult Result;
        std::vector<ParamSlot> Slots(Skeleton.Params.size());
        bool PackLocked = false;
        INK_RETURN_IF(!bindExplicitArgs(Skeleton, ExplicitArgs, UseScope, Slots, PackLocked, IsSfinaeContext, UseSource, UseSpan, Result), Result);
        INK_RETURN_IF(!fillEmptyPackAndDefaults(Skeleton, true, Slots, IsSfinaeContext, UseSource, UseSpan, Result), Result);
        WhereCursor Cursor;
        static_cast<void>(finalizeAndCheckWhere(Skeleton, Slots, {}, Cursor, IsSfinaeContext, UseSource, UseSpan, Result));
        return Result;
    }

    DeductionResult GenericDeducer::matchTypePattern(const TemplateSkeleton& Skeleton, const ast::TypeNode* PatternNode, hir::TypeId ConcreteType, ScopeId UseScope, bool IsSfinaeContext, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        DeductionResult Result;
        std::vector<ParamSlot> Slots(Skeleton.Params.size());
        if (!unifyPatternWithType(Skeleton, PatternNode, ConcreteType, false, false, Slots, false, UseScope, UseSource, UseSpan))
        {
            Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
            return Result;
        }
        INK_RETURN_IF(!fillEmptyPackAndDefaults(Skeleton, false, Slots, IsSfinaeContext, UseSource, UseSpan, Result), Result);
        WhereCursor Cursor;
        static_cast<void>(finalizeAndCheckWhere(Skeleton, Slots, {}, Cursor, IsSfinaeContext, UseSource, UseSpan, Result));
        return Result;
    }

    template <typename GetElement>
    bool GenericDeducer::deduceParameterPack(const TemplateSkeleton& Skeleton, const ast::TypeNode* Pattern, std::size_t Count, GetElement Get, bool IsCall, std::vector<ParamSlot>& Slots, bool PackLocked, ScopeId Scope, core::SourceId Source)
    {
        std::size_t Index = 0U;
        while (Index < Skeleton.Params.size() && !Skeleton.Params[Index].IsPack)
        {
            ++Index;
        }
        INK_RETURN_IF(Index == Skeleton.Params.size(), true);
        if (PackLocked)
        {
            return Slots[Index].Bound && Slots[Index].Bound->packElements().size() == Count;
        }

        // Match a scalar slot at each position. Other bindings (e.g. T in
        // Pair[T, Us]...) are shared across every element of the expansion.
        TemplateSkeleton ElementSkeleton = Skeleton;
        ElementSkeleton.Params[Index].IsPack = false;
        std::vector<hir::GenericArg> Elements;
        Elements.reserve(Count);
        const auto Previous = Slots[Index].Bound;
        for (std::size_t I = 0; I < Count; ++I)
        {
            const auto [Type, Span] = Get(I);
            Slots[Index] = {};
            INK_RETURN_IF(!unifyPatternWithType(ElementSkeleton, Pattern, Type, IsCall, IsCall, Slots, false, Scope, Source, Span) || !Slots[Index].Bound, false);
            Elements.push_back(*Slots[Index].Bound);
        }
        const auto Pack = hir::GenericArg::makePack(Session.hirArena().copySlice<hir::GenericArg>(Elements));
        if (Previous && *Previous != Pack)
        {
            Slots[Index].Conflict = true;
            return false;
        }
        Slots[Index] = {};
        Slots[Index].Bound = Pack;
        return true;
    }

    DeductionResult GenericDeducer::deduceForExpectedFuncType(const TemplateSkeleton& Skeleton, bool HasExplicitGenericArgs, std::span<const ast::GenericArg> ExplicitArgs, const hir::SemFuncSig& ExpectedSig, ScopeId UseScope, bool IsSfinaeContext, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        DeductionResult Result;
        const auto* FnAst = ast::dynCast<ast::FuncDecl>(Skeleton.AstDecl);
        if (FnAst == nullptr)
        {
            Result.Failure = DeductionFailureKind::SfinaeRejected;
            return Result;
        }
        std::vector<ParamSlot> Slots(Skeleton.Params.size());
        bool PackLocked = false;
        if (HasExplicitGenericArgs)
        {
            INK_RETURN_IF(!bindExplicitArgs(Skeleton, ExplicitArgs, UseScope, Slots, PackLocked, IsSfinaeContext, UseSource, UseSpan, Result), Result);
        }

        // Unify parameter list against ExpectedSig.Params (supporting single param pack).
        std::optional<std::size_t> PackParamIdx;
        for (std::size_t I = 0U; I < FnAst->Params.Params.size(); ++I)
        {
            if (const auto* N = FnAst->Params.Params[I].normal(); N != nullptr && N->IsPack)
            {
                PackParamIdx = I;
                break;
            }
        }
        if (!PackParamIdx.has_value())
        {
            if (FnAst->Params.Params.size() != ExpectedSig.Params.size())
            {
                Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                return Result;
            }
            for (std::size_t I = 0U; I < FnAst->Params.Params.size(); ++I)
            {
                const auto* N = FnAst->Params.Params[I].normal();
                if (N != nullptr && N->Type != nullptr)
                {
                    if (!unifyPatternWithType(Skeleton, N->Type, ExpectedSig.Params[I].Type, false, false, Slots, PackLocked, UseScope, UseSource, UseSpan))
                    {
                        Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                        return Result;
                    }
                }
            }
        }
        else
        {
            const std::size_t PrefixLen = *PackParamIdx;
            const std::size_t SuffixLen = FnAst->Params.Params.size() - 1U - PrefixLen;
            if (ExpectedSig.Params.size() < PrefixLen + SuffixLen)
            {
                Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                return Result;
            }
            for (std::size_t I = 0U; I < PrefixLen; ++I)
            {
                const auto* N = FnAst->Params.Params[I].normal();
                if (N != nullptr && !unifyPatternWithType(Skeleton, N->Type, ExpectedSig.Params[I].Type, false, false, Slots, PackLocked, UseScope, UseSource, UseSpan))
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
            }
            const std::size_t MidLen = ExpectedSig.Params.size() - PrefixLen - SuffixLen;
            const auto* PackN = FnAst->Params.Params[*PackParamIdx].normal();
            if (PackN != nullptr && PackN->Type != nullptr)
            {
                auto getElement = [&](std::size_t I)
                {
                    return std::pair{ExpectedSig.Params[PrefixLen + I].Type, UseSpan};
                };
                if (!deduceParameterPack(Skeleton, PackN->Type, MidLen, getElement, false, Slots, PackLocked, UseScope, UseSource))
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
            }
            for (std::size_t I = 0U; I < SuffixLen; ++I)
            {
                const auto* N = FnAst->Params.Params[PrefixLen + 1U + I].normal();
                if (N != nullptr && !unifyPatternWithType(Skeleton, N->Type, ExpectedSig.Params[PrefixLen + MidLen + I].Type, false, false, Slots, PackLocked, UseScope, UseSource, UseSpan))
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
            }
        }

        // Expected FuncType also deduces from ReturnType!
        if (FnAst->ReturnType != nullptr && ExpectedSig.ReturnType.valid())
        {
            if (!unifyPatternWithType(Skeleton, FnAst->ReturnType, ExpectedSig.ReturnType, false, false, Slots, PackLocked, UseScope, UseSource, UseSpan))
            {
                Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                return Result;
            }
        }

        INK_RETURN_IF(!fillEmptyPackAndDefaults(Skeleton, HasExplicitGenericArgs, Slots, IsSfinaeContext, UseSource, UseSpan, Result), Result);
        WhereCursor Cursor;
        static_cast<void>(finalizeAndCheckWhere(Skeleton, Slots, {}, Cursor, IsSfinaeContext, UseSource, UseSpan, Result));
        return Result;
    }

    DeductionResult GenericDeducer::deduceForCall(const TemplateSkeleton& Skeleton, bool HasExplicitGenericArgs, std::span<const ast::GenericArg> ExplicitArgs, std::span<const CallArgCandidateView> CallArgs, ScopeId CallScope, bool IsSfinaeContext, bool DeferContextualLambdaBody, core::SourceId CallSource, core::SourceRange CallSpan, const hir::MonomorphKey* HostInstance, std::size_t FirstExplicit)
    {
        DeductionResult Result;
        const auto* FnAst = ast::dynCast<ast::FuncDecl>(Skeleton.AstDecl);
        const auto* Decorator = ast::dynCast<ast::DecoratorDecl>(Skeleton.AstDecl);
        if (!FnAst && (!Decorator || Decorator->Params.Params.empty()))
        {
            Result.Failure = DeductionFailureKind::SfinaeRejected;
            return Result;
        }

        std::vector<ParamSlot> Slots(Skeleton.Params.size());
        bool PackLocked = false;
        if (HasExplicitGenericArgs)
        {
            INK_RETURN_IF(!bindExplicitArgs(Skeleton, ExplicitArgs, CallScope, Slots, PackLocked, IsSfinaeContext, CallSource, CallSpan, Result, FirstExplicit), Result);
        }

        // The first decorator argument is supplied by the compiler.
        const auto RawParams = FnAst ? FnAst->Params.Params : Decorator->Params.Params.subspan(1U);
        std::optional<std::size_t> PackParamPos;
        for (std::size_t P = 0U; P < RawParams.size(); ++P)
        {
            if (const auto* N = RawParams[P].normal(); N != nullptr && N->IsPack)
            {
                PackParamPos = P;
                break;
            }
        }

        std::vector<std::optional<std::size_t>> ParamToArg(RawParams.size());
        std::vector<std::size_t> PackArgIndices;
        bool SeenNamedArg = false;
        std::size_t NextPosParam = 0U;
        for (std::size_t A = 0U; A < CallArgs.size(); ++A)
        {
            const auto& Arg = CallArgs[A];
            if (Arg.Label.has_value())
            {
                SeenNamedArg = true;
                std::optional<std::size_t> FoundP;
                for (std::size_t P = 0U; P < RawParams.size(); ++P)
                {
                    if (const auto* N = RawParams[P].normal(); N != nullptr && !N->IsPack && N->Name.isIdentifier() && N->Name.identifier() == *Arg.Label)
                    {
                        FoundP = P;
                        break;
                    }
                }
                if (!FoundP.has_value() || ParamToArg[*FoundP].has_value())
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
                ParamToArg[*FoundP] = A;
            }
            else
            {
                if (SeenNamedArg)
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
                if (PackParamPos.has_value() && NextPosParam >= *PackParamPos)
                {
                    PackArgIndices.push_back(A);
                }
                else
                {
                    if (NextPosParam >= RawParams.size())
                    {
                        if (!FnAst || !FnAst->Params.HasCVariadic)
                        {
                            Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                            return Result;
                        }
                        break;
                    }
                    ParamToArg[NextPosParam] = A;
                    ++NextPosParam;
                }
            }
        }

        // Verify required non-pack params have an argument or default.
        for (std::size_t P = 0U; P < RawParams.size(); ++P)
        {
            const auto* N = RawParams[P].normal();
            if (N != nullptr && !N->IsPack && !ParamToArg[P].has_value() && N->DefaultValue == nullptr)
            {
                Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                return Result;
            }
        }

        std::vector<DeductionArgumentPosition> DeferredLambdas;

        // Unify non-pack parameters with bound call args.
        for (std::size_t P = 0U; P < RawParams.size(); ++P)
        {
            const auto* N = RawParams[P].normal();
            if (N == nullptr || N->IsPack || !ParamToArg[P].has_value())
            {
                continue;
            }
            const std::size_t ArgIdx = *ParamToArg[P];
            const CallArgCandidateView& Arg = CallArgs[ArgIdx];
            if (Arg.IsDeferredContextualLambda && DeferContextualLambdaBody)
            {
                DeferredLambdas.push_back({static_cast<std::uint32_t>(ArgIdx), static_cast<std::uint32_t>(P), Arg.LambdaIndex, std::nullopt});
                continue;
            }
            hir::TypeId EffectiveArgType = Arg.Type;
            if (Arg.IsUntypedInt)
            {
                EffectiveArgType = Session.typeTable().builtinComptimeInt();
            }
            else if (Arg.IsUntypedFloat)
            {
                EffectiveArgType = Session.typeTable().builtinComptimeFloat();
            }
            else if (Arg.IsNullPtr)
            {
                EffectiveArgType = Session.typeTable().builtinUntypedNullptr();
            }
            if (!unifyPatternWithType(Skeleton, N->Type, EffectiveArgType, true, true, Slots, PackLocked, CallScope, CallSource, Arg.Span))
            {
                Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                return Result;
            }
        }

        // Unify parameter pack (`args: Ts...`, `args: &const Ts...`, `forward args: Ts...`, `ps: Pair[T, Us]...`).
        if (PackParamPos.has_value())
        {
            const auto* PackN = RawParams[*PackParamPos].normal();
            if (PackN != nullptr && PackN->Type != nullptr)
            {
                auto getElement = [&](std::size_t I)
                {
                    const auto& Arg = CallArgs[PackArgIndices[I]];
                    hir::TypeId Type = Arg.Type;
                    if (Arg.IsUntypedInt)
                    {
                        Type = Session.typeTable().builtinInt(64U, hir::Signedness::Signed);
                    }
                    else if (Arg.IsUntypedFloat)
                    {
                        Type = hir::TypeTable::builtin(hir::BuiltinType::F64);
                    }
                    return std::pair{Type, Arg.Span};
                };
                if (!deduceParameterPack(Skeleton, PackN->Type, PackArgIndices.size(), getElement, true, Slots, PackLocked, CallScope, CallSource))
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
            }
        }

        // Handle contextual lambda barrier if any lambdas were deferred!
        if (!DeferredLambdas.empty())
        {
            auto Cont = std::make_unique<DeductionContinuation>();
            Cont->HasExplicitGenericArgs = HasExplicitGenericArgs;
            Cont->PackLengthLocked = PackLocked;
            Cont->HostInstance = HostInstance;
            Cont->ParamToArg = ParamToArg;
            Cont->PackArgIndices = PackArgIndices;
            Cont->SavedCallArgs.assign(CallArgs.begin(), CallArgs.end());
            Cont->Bindings.resize(Slots.size());
            Cont->ExplicitBindings.resize(Slots.size());
            std::unordered_set<core::Name> UnboundNames;
            for (std::size_t I = 0U; I < Slots.size(); ++I)
            {
                Cont->Bindings[I] = Slots[I].Bound;
                Cont->ExplicitBindings[I] = Slots[I].Explicit;
                if (!Slots[I].Bound.has_value())
                {
                    UnboundNames.insert(Skeleton.Params[I].Name);
                    Cont->PendingParameters.push_back(static_cast<std::uint32_t>(I));
                }
            }
            // Partially evaluate any non-pack, non-splice prefix where constraints that don't mention UnboundNames!
            const ScopeId PartialScope = buildSubstScope(Skeleton, Slots, HostInstance);
            if (Skeleton.WhereAst != nullptr)
            {
                while (Cont->NextWhere.Item < Skeleton.WhereAst->Items.size())
                {
                    const auto& Item = Skeleton.WhereAst->Items[Cont->NextWhere.Item];
                    if (Item.PackExpansion.has_value() || ast::isa<ast::SpliceExpr>(Item.Predicate) || exprMentionsAnyName(Item.Predicate, UnboundNames))
                    {
                        break;
                    }
                    bool HardErr = false;
                    const auto Eval = evaluateShortCircuitBool(Session, Services, Item.Predicate, PartialScope, IsSfinaeContext, CallSource, Item.Span, HardErr);
                    if (Session.queryEngine().hasPendingExpansionWait())
                    {
                        Result.Wait = PendingExpansionWait{};
                        return Result;
                    }
                    ++Cont->NextWhere.Item;
                    if (!Eval.has_value() || !*Eval)
                    {
                        Result.Failure = HardErr ? DeductionFailureKind::HardError : DeductionFailureKind::SfinaeRejected;
                        return Result;
                    }
                }
            }
            // Compute known expected signatures for deferred lambdas using bound template args!
            for (auto& LamPos : DeferredLambdas)
            {
                const auto* N = RawParams[LamPos.Parameter].normal();
                if (N != nullptr && N->Type != nullptr && !typeMentionsAnyName(N->Type, UnboundNames))
                {
                    const hir::TypeId Expected = Types.resolveTypeNode(N->Type, PartialScope, {}, TypePositionKind::ValueParam, nullptr, false);
                    if (Expected.valid() && Expected != Session.typeTable().builtinError())
                    {
                        LamPos.ExpectedType = Expected;
                    }
                }
                else if (N != nullptr && N->Type != nullptr && ast::isa<ast::FuncType>(N->Type))
                {
                    // Even if return type is unbound (e.g. func(T) -> R with T bound), build partial FuncType with Error return so caller knows param types!
                    const auto* FPat = ast::cast<ast::FuncType>(N->Type);
                    bool AllParamsKnown = true;
                    std::vector<hir::SemFuncParam> KnownParams;
                    for (const auto& FP : FPat->Params)
                    {
                        if (FP.IsPackExpansion || typeMentionsAnyName(FP.Type, UnboundNames))
                        {
                            AllParamsKnown = false;
                            break;
                        }
                        const hir::TypeId PTy = Types.resolveTypeNode(FP.Type, PartialScope, {}, TypePositionKind::ValueParam, nullptr, false);
                        if (!PTy.valid() || PTy == Session.typeTable().builtinError())
                        {
                            AllParamsKnown = false;
                            break;
                        }
                        KnownParams.push_back({PTy});
                    }
                    if (AllParamsKnown)
                    {
                        hir::SemFuncSig PartialSig;
                        PartialSig.Spelling = FPat->Spelling;
                        PartialSig.Params = KnownParams;
                        PartialSig.ReturnType = !typeMentionsAnyName(FPat->ReturnType, UnboundNames) ? Types.resolveTypeNode(FPat->ReturnType, PartialScope, {}, TypePositionKind::ReturnType, nullptr, false) : Session.typeTable().builtinError();
                        LamPos.ExpectedType = Session.typeTable().internFunc(PartialSig);
                    }
                }
            }
            Cont->Arguments = std::move(DeferredLambdas);
            Result.Continuation = std::move(Cont);
            return Result;
        }

        INK_RETURN_IF(!fillEmptyPackAndDefaults(Skeleton, HasExplicitGenericArgs, Slots, IsSfinaeContext, CallSource, CallSpan, Result, HostInstance), Result);

        // Compute ForwardModes in declaration + pack expansion order!
        const ScopeId SubstScope = buildSubstScope(Skeleton, Slots, HostInstance);
        std::vector<hir::ForwardMode> ForwardModes;
        for (std::size_t P = 0U; P < RawParams.size(); ++P)
        {
            const auto* N = RawParams[P].normal();
            if (N == nullptr || !N->IsForward)
            {
                continue;
            }
            if (N->IsPack)
            {
                const PackLengthMap PacksMap = PackExpander::buildPackLengthMap(Session, SubstScope);
                std::vector<core::Name> PackNames;
                std::size_t Len = 0U;
                if (!Packs.collectParticipatingPacks(RawParams[P], PacksMap, PackNames, Len, CallSource, RawParams[P].Span))
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
                for (std::size_t E = 0U; E < Len && E < PackArgIndices.size(); ++E)
                {
                    const ScopeId ElemScope = Session.nameResolver().createScope(SubstScope, Skeleton.OriginModule, ScopeKind::TemplateParams);
                    for (const core::Name PName : PackNames)
                    {
                        if (const hir::GenericArg* PackArg = findBoundPackArg(Session, SubstScope, PName); PackArg != nullptr && E < PackArg->packElements().size())
                        {
                            Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = PackArg->packElements()[E];
                        }
                    }
                    const hir::TypeId BaseTy = Types.resolveTypeNode(N->Type, ElemScope, {}, TypePositionKind::ForwardParam, nullptr, true);
                    bool FwdOk = true;
                    const hir::ForwardMode Mode = computeForwardMode(Session, BaseTy, CallArgs[PackArgIndices[E]], FwdOk);
                    if (!FwdOk)
                    {
                        Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                        return Result;
                    }
                    ForwardModes.push_back(Mode);
                }
            }
            else if (ParamToArg[P].has_value())
            {
                const hir::TypeId BaseTy = Types.resolveTypeNode(N->Type, SubstScope, {}, TypePositionKind::ForwardParam, nullptr, true);
                bool FwdOk = true;
                const hir::ForwardMode Mode = computeForwardMode(Session, BaseTy, CallArgs[*ParamToArg[P]], FwdOk);
                if (!FwdOk)
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
                ForwardModes.push_back(Mode);
            }
        }

        WhereCursor Cursor;
        static_cast<void>(finalizeAndCheckWhere(Skeleton, Slots, std::move(ForwardModes), Cursor, IsSfinaeContext, CallSource, CallSpan, Result, HostInstance));
        return Result;
    }

    DeductionResult GenericDeducer::finishDeductionAfterLambdaBarrier(const TemplateSkeleton& Skeleton, DeductionResult&& PartialResult, std::span<const CallArgCandidateView> CheckedLambdas, ScopeId CallScope, bool IsSfinaeContext, core::SourceId CallSource, core::SourceRange CallSpan)
    {
        DeductionResult Result;
        if (!PartialResult.Continuation)
        {
            return std::move(PartialResult);
        }
        const auto* FnAst = ast::dynCast<ast::FuncDecl>(Skeleton.AstDecl);
        if (FnAst == nullptr)
        {
            Result.Failure = DeductionFailureKind::SfinaeRejected;
            return Result;
        }
        auto Cont = std::move(PartialResult.Continuation);
        std::vector<ParamSlot> Slots(Skeleton.Params.size());
        for (std::size_t I = 0U; I < Slots.size() && I < Cont->Bindings.size(); ++I)
        {
            Slots[I].Bound = Cont->Bindings[I];
            Slots[I].Explicit = I < Cont->ExplicitBindings.size() && Cont->ExplicitBindings[I];
        }

        // Unify each deferred lambda parameter with its newly-checked lambda signature!
        for (const auto& LamPos : Cont->Arguments)
        {
            if (!LamPos.LambdaIndex.has_value() || *LamPos.LambdaIndex >= CheckedLambdas.size())
            {
                Result.Failure = DeductionFailureKind::SfinaeRejected;
                return Result;
            }
            const auto& Checked = CheckedLambdas[*LamPos.LambdaIndex];
            const auto* N = FnAst->Params.Params[LamPos.Parameter].normal();
            if (N != nullptr && N->Type != nullptr)
            {
                if (!unifyPatternWithType(Skeleton, N->Type, Checked.Type, true, true, Slots, Cont->PackLengthLocked, CallScope, CallSource, Checked.Span))
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
            }
        }

        INK_RETURN_IF(!fillEmptyPackAndDefaults(Skeleton, Cont->HasExplicitGenericArgs, Slots, IsSfinaeContext, CallSource, CallSpan, Result, Cont->HostInstance), Result);
        // Compute ForwardModes across both pre-barrier and checked-lambda arguments.
        const ScopeId SubstScope = buildSubstScope(Skeleton, Slots, Cont->HostInstance);
        std::vector<CallArgCandidateView> EffectiveCallArgs = Cont->SavedCallArgs;
        for (const auto& LamPos : Cont->Arguments)
        {
            if (LamPos.LambdaIndex.has_value() && *LamPos.LambdaIndex < CheckedLambdas.size() && LamPos.ExpandedArgument < EffectiveCallArgs.size())
            {
                EffectiveCallArgs[LamPos.ExpandedArgument] = CheckedLambdas[*LamPos.LambdaIndex];
            }
        }
        std::vector<hir::ForwardMode> ForwardModes;
        const auto RawParams = FnAst->Params.Params;
        for (std::size_t P = 0U; P < RawParams.size(); ++P)
        {
            const auto* N = RawParams[P].normal();
            if (N == nullptr || !N->IsForward)
            {
                continue;
            }
            if (N->IsPack)
            {
                const PackLengthMap PacksMap = PackExpander::buildPackLengthMap(Session, SubstScope);
                std::vector<core::Name> PackNames;
                std::size_t Len = 0U;
                if (!Packs.collectParticipatingPacks(RawParams[P], PacksMap, PackNames, Len, CallSource, RawParams[P].Span))
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
                for (std::size_t E = 0U; E < Len && E < Cont->PackArgIndices.size(); ++E)
                {
                    const ScopeId ElemScope = Session.nameResolver().createScope(SubstScope, Skeleton.OriginModule, ScopeKind::TemplateParams);
                    for (const core::Name PName : PackNames)
                    {
                        if (const hir::GenericArg* PackArg = findBoundPackArg(Session, SubstScope, PName); PackArg != nullptr && E < PackArg->packElements().size())
                        {
                            Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = PackArg->packElements()[E];
                        }
                    }
                    const hir::TypeId BaseTy = Types.resolveTypeNode(N->Type, ElemScope, {}, TypePositionKind::ForwardParam, nullptr, true);
                    bool FwdOk = true;
                    const hir::ForwardMode Mode = computeForwardMode(Session, BaseTy, EffectiveCallArgs[Cont->PackArgIndices[E]], FwdOk);
                    if (!FwdOk)
                    {
                        Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                        return Result;
                    }
                    ForwardModes.push_back(Mode);
                }
            }
            else if (P < Cont->ParamToArg.size() && Cont->ParamToArg[P].has_value() && *Cont->ParamToArg[P] < EffectiveCallArgs.size())
            {
                const hir::TypeId BaseTy = Types.resolveTypeNode(N->Type, SubstScope, {}, TypePositionKind::ForwardParam, nullptr, true);
                bool FwdOk = true;
                const hir::ForwardMode Mode = computeForwardMode(Session, BaseTy, EffectiveCallArgs[*Cont->ParamToArg[P]], FwdOk);
                if (!FwdOk)
                {
                    Result.Failure = IsSfinaeContext ? DeductionFailureKind::SfinaeRejected : DeductionFailureKind::HardError;
                    return Result;
                }
                ForwardModes.push_back(Mode);
            }
        }
        // Resume where evaluation from Cont->NextWhere so already-evaluated prefix constraints are NEVER replayed!
        WhereCursor Cursor = Cont->NextWhere;
        static_cast<void>(finalizeAndCheckWhere(Skeleton, Slots, std::move(ForwardModes), Cursor, IsSfinaeContext, CallSource, CallSpan, Result, Cont->HostInstance));
        return Result;
    }

    DeductionResult GenericDeducer::deduceOuterTypeArgs(const TemplateSkeleton& OwnerTypeOrAliasSkeleton, core::Name TargetMemberName, bool HasExplicitMethodArgs, std::span<const ast::GenericArg> ExplicitMethodArgs, std::span<const CallArgCandidateView> CallArgs, ScopeId CallScope, std::optional<hir::TypeId> PlacementPtrType, core::SourceId CallSource, core::SourceRange CallSpan)
    {
        DeductionResult Result;
        const SemDeclHeader* OwnerHdr = Session.findLoadedDeclHeader(OwnerTypeOrAliasSkeleton.TemplateDef);
        if (OwnerHdr == nullptr)
        {
            Result.Failure = DeductionFailureKind::HardError;
            return Result;
        }

        // 1. Placement `new[ptr] Wrapper(v)` with known `*Wrapper[T]`: deduce directly from placement pointer!
        if (PlacementPtrType.has_value() && PlacementPtrType->valid())
        {
            const auto& PtrInfo = Session.typeTable().get(*PlacementPtrType);
            if (PtrInfo.Kind == hir::SemTypeKind::Pointer && PtrInfo.ElementType.valid())
            {
                const auto& Pointee = Session.typeTable().get(PtrInfo.ElementType);
                if (Pointee.Kind == hir::SemTypeKind::NominalInstance && Pointee.NominalDef == OwnerTypeOrAliasSkeleton.TemplateDef && Pointee.InstanceKey != nullptr)
                {
                    Result.CanonicalArgs.assign(Pointee.InstanceKey->CanonicalArgs.begin(), Pointee.InstanceKey->CanonicalArgs.end());
                    return Result;
                }
            }
        }

        // 2. Generic `using` alias (e.g. `template[T: type] using SamePair = Pair[T, T]; SamePair(1, 2)`):
        if (OwnerHdr->Kind == SemDeclKind::TypeAlias && OwnerHdr->AstDecl != nullptr)
        {
            const auto* AliasAst = ast::cast<ast::TypeAliasDecl>(OwnerHdr->AstDecl);
            if (const auto* RhsNamed = namedTypeFromExpr(Session.syntheticAstContext(), AliasAst->AliasedExpr); RhsNamed != nullptr && RhsNamed->Segments.size() == 1U && RhsNamed->Segments[0].name() != nullptr && RhsNamed->Segments[0].name()->isIdentifier())
            {
                const core::Name TargetName = RhsNamed->Segments[0].name()->identifier();
                const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(OwnerTypeOrAliasSkeleton.DefinitionScope, TargetName, {}, 0U));
                if (Lookup && Lookup->Kind == LookupOutcomeKind::Decls && !Lookup->Decls.empty())
                {
                    const auto TargetSkelRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Lookup->Decls.front()));
                    if (const TemplateSkeleton* TargetSkel = TargetSkelRes ? *TargetSkelRes : nullptr)
                    {
                        auto TargetDeduced = deduceOuterTypeArgs(*TargetSkel, TargetMemberName, HasExplicitMethodArgs, ExplicitMethodArgs, CallArgs, CallScope, PlacementPtrType, CallSource, CallSpan);
                        if (!TargetDeduced.succeeded())
                        {
                            return TargetDeduced;
                        }
                        // Build concrete Target[TargetDeduced.CanonicalArgs] and match AliasAst RHS against it to recover alias's own params!
                        const auto* TargetKey = Session.internMonomorphKey({.TemplateDef = TargetSkel->TemplateDef, .CanonicalArgs = TargetDeduced.CanonicalArgs});
                        const hir::TypeId TargetInstType = Session.typeTable().internNominalInstance(TargetSkel->TemplateDef, *TargetKey, hir::TypeFlags::None);
                        return matchTypePattern(OwnerTypeOrAliasSkeleton, RhsNamed, TargetInstType, CallScope, false, CallSource, CallSpan);
                    }
                }
            }
        }

        const bool IsCtorQuery = TargetMemberName == core::NAME_None || core::NamePool::instance().text(TargetMemberName) == protocolName(ProtocolMethod::Construct);
        std::vector<std::vector<hir::GenericArg>> Solutions;
        auto AddSolution = [&](std::vector<hir::GenericArg> Args)
        {
            const auto* Key = Session.internMonomorphKey({.TemplateDef = OwnerTypeOrAliasSkeleton.TemplateDef, .CanonicalArgs = Args});
            for (const auto& Existing : Solutions)
            {
                const auto* ExistKey = Session.internMonomorphKey({.TemplateDef = OwnerTypeOrAliasSkeleton.TemplateDef, .CanonicalArgs = Existing});
                if (ExistKey == Key)
                {
                    return;
                }
            }
            Solutions.push_back(std::move(Args));
        };

        auto TryDeduceFromFuncAst = [&](const TemplateSkeleton& SkelForParams, const ast::FuncDecl* FnAst, bool IsStaticOrCtor)
        {
            if (FnAst == nullptr)
            {
                return;
            }
            // Synthesize a temporary skeleton combining Owner's params with FnAst (plus method's own params if any).
            TemplateSkeleton Combined = SkelForParams;
            Combined.AstDecl = FnAst;
            const std::size_t OwnerParamCount = SkelForParams.Params.size();
            if (FnAst->modifiers().Template != nullptr)
            {
                // Append method's template params after owner's params so both can be deduced!
                for (const auto& MP : FnAst->modifiers().Template->Params)
                {
                    if (const auto* Normal = MP.normal(); Normal != nullptr && Normal->Name.isIdentifier())
                    {
                        TemplateParamDesc Desc;
                        Desc.Name = Normal->Name.identifier();
                        Desc.ValueParamTypeAst = Normal->Type;
                        if (Normal->Type)
                        {
                            std::unordered_set<core::Name> OuterNames;
                            for (const auto& Param : Combined.Params)
                            {
                                OuterNames.insert(Param.Name);
                            }
                            Desc.TypeIsDependent = typeMentionsAnyName(Normal->Type, OuterNames);
                            if (!Desc.TypeIsDependent)
                            {
                                Desc.ResolvedValueParamType = Types.resolveTypeNode(Normal->Type, SkelForParams.DefinitionScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
                                INK_RETURN_IF(Desc.ResolvedValueParamType == Session.typeTable().builtinError(), );
                            }
                            Desc.IsTypeParam = !Desc.TypeIsDependent && Desc.ResolvedValueParamType == Session.typeTable().builtinMetaType();
                        }
                        Desc.IsPack = Normal->IsPack;
                        Desc.HasDefault = Normal->DefaultValue != nullptr;
                        Desc.DefaultArgAst = Normal->DefaultValue;
                        Desc.Span = MP.Span;
                        Combined.Params.push_back(std::move(Desc));
                    }
                }
            }
            // If non-static instance method called as Type.method(selfObj, args...), prepend implicit Self param!
            std::span<const CallArgCandidateView> EffectiveArgs = CallArgs;
            if (!IsStaticOrCtor && FnAst->Receiver.has_value() && !CallArgs.empty())
            {
                const auto& Receiver = CallArgs.front();
                if (Receiver.Type.valid())
                {
                    const auto& Info = Session.typeTable().get(Receiver.Type);
                    if (Info.Kind == hir::SemTypeKind::NominalInstance && Info.NominalDef == OwnerTypeOrAliasSkeleton.TemplateDef && Info.InstanceKey && Info.InstanceKey->CanonicalArgs.size() == OwnerParamCount)
                    {
                        const auto Args = Info.InstanceKey->CanonicalArgs;
                        AddSolution(std::vector<hir::GenericArg>(Args.begin(), Args.end()));
                        return;
                    }
                }
                EffectiveArgs = CallArgs.subspan(1U);
            }
            // Explicit arguments describe the method suffix only. Owner slots remain available for deduction.
            auto Deduced = deduceForCall(Combined, HasExplicitMethodArgs, ExplicitMethodArgs, EffectiveArgs, CallScope, true, false, CallSource, CallSpan, nullptr, OwnerParamCount);
            if (Deduced.succeeded() && Deduced.CanonicalArgs.size() >= OwnerParamCount)
            {
                std::vector<hir::GenericArg> OwnerArgs(Deduced.CanonicalArgs.begin(), Deduced.CanonicalArgs.begin() + static_cast<std::ptrdiff_t>(OwnerParamCount));
                AddSolution(std::move(OwnerArgs));
            }
        };

        // 3. Collect candidates from OwnerTypeOrAliasSkeleton's known deductible members (and synthesized field constructor).
        bool HasUserCtor = false;
        if (const auto* CompAst = ast::dynCast<ast::CompositeTypeDecl>(OwnerTypeOrAliasSkeleton.AstDecl); CompAst != nullptr && CompAst->Members)
        {
            for (const ast::Decl* M : *CompAst->Members)
            {
                if (const auto* Fn = ast::dynCast<ast::FuncDecl>(M); Fn != nullptr && Fn->Name.isIdentifier())
                {
                    const auto MName = Fn->Name.identifier();
                    const bool IsCtor = core::NamePool::instance().text(MName) == protocolName(ProtocolMethod::Construct);
                    if (IsCtor)
                    {
                        HasUserCtor = true;
                    }
                    if ((IsCtorQuery && IsCtor) || (!IsCtorQuery && MName == TargetMemberName))
                    {
                        TryDeduceFromFuncAst(OwnerTypeOrAliasSkeleton, Fn, IsCtor || Fn->modifiers().IsStatic);
                    }
                }
            }
            // Synthesized field constructor when no user __construct__ exists!
            if (IsCtorQuery && !HasUserCtor)
            {
                std::vector<const ast::TypeNode*> FieldTypes;
                std::vector<core::Name> FieldNames;
                std::vector<bool> FieldHasDefault;
                for (const ast::Decl* M : *CompAst->Members)
                {
                    if (const auto* Var = ast::dynCast<ast::VarDecl>(M); Var != nullptr && !Var->modifiers().IsStatic)
                    {
                        for (const auto& B : Var->Bindings)
                        {
                            FieldTypes.push_back(B.Type);
                            FieldNames.push_back((B.Target != nullptr && B.Target->name() != nullptr && B.Target->name()->isIdentifier()) ? B.Target->name()->identifier() : core::NAME_None);
                            FieldHasDefault.push_back(B.Init != nullptr);
                        }
                    }
                }
                if (CallArgs.size() <= FieldTypes.size())
                {
                    std::vector<ParamSlot> Slots(OwnerTypeOrAliasSkeleton.Params.size());
                    std::vector<bool> FieldBound(FieldTypes.size(), false);
                    bool AllMatched = true;
                    bool SeenNamed = false;
                    std::size_t NextPos = 0U;
                    for (std::size_t I = 0U; I < CallArgs.size(); ++I)
                    {
                        std::size_t FieldIdx = 0U;
                        if (CallArgs[I].Label.has_value())
                        {
                            SeenNamed = true;
                            const auto It = std::ranges::find(FieldNames, *CallArgs[I].Label);
                            if (It == FieldNames.end())
                            {
                                AllMatched = false;
                                break;
                            }
                            FieldIdx = static_cast<std::size_t>(It - FieldNames.begin());
                        }
                        else
                        {
                            if (SeenNamed || NextPos >= FieldTypes.size())
                            {
                                AllMatched = false;
                                break;
                            }
                            FieldIdx = NextPos++;
                        }
                        if (FieldBound[FieldIdx])
                        {
                            AllMatched = false;
                            break;
                        }
                        FieldBound[FieldIdx] = true;
                        hir::TypeId EffectiveTy = CallArgs[I].Type;
                        if (CallArgs[I].IsUntypedInt)
                        {
                            EffectiveTy = Session.typeTable().builtinComptimeInt();
                        }
                        else if (CallArgs[I].IsUntypedFloat)
                        {
                            EffectiveTy = Session.typeTable().builtinComptimeFloat();
                        }
                        else if (CallArgs[I].IsNullPtr)
                        {
                            EffectiveTy = Session.typeTable().builtinUntypedNullptr();
                        }
                        if (!unifyPatternWithType(OwnerTypeOrAliasSkeleton, FieldTypes[FieldIdx], EffectiveTy, true, true, Slots, false, CallScope, CallSource, CallArgs[I].Span))
                        {
                            AllMatched = false;
                            break;
                        }
                    }
                    if (AllMatched)
                    {
                        for (std::size_t F = 0U; F < FieldTypes.size(); ++F)
                        {
                            if (!FieldBound[F] && !FieldHasDefault[F])
                            {
                                AllMatched = false;
                                break;
                            }
                        }
                    }
                    DeductionResult TempRes;
                    WhereCursor Cur;
                    if (AllMatched && fillEmptyPackAndDefaults(OwnerTypeOrAliasSkeleton, false, Slots, true, CallSource, CallSpan, TempRes) && finalizeAndCheckWhere(OwnerTypeOrAliasSkeleton, Slots, {}, Cur, true, CallSource, CallSpan, TempRes))
                    {
                        AddSolution(std::move(TempRes.CanonicalArgs));
                    }
                }
            }
        }
        else if (const auto* AttrAst = ast::dynCast<ast::AttributeDecl>(OwnerTypeOrAliasSkeleton.AstDecl); AttrAst != nullptr && IsCtorQuery)
        {
            std::vector<const ast::TypeNode*> FieldTypes;
            std::vector<core::Name> FieldNames;
            std::vector<bool> FieldHasDefault;
            if (AttrAst->Params.has_value())
            {
                for (const auto& P : AttrAst->Params->Params)
                {
                    if (const auto* Normal = P.normal(); Normal != nullptr && Normal->Name.isIdentifier())
                    {
                        FieldTypes.push_back(Normal->Type);
                        FieldNames.push_back(Normal->Name.identifier());
                        FieldHasDefault.push_back(Normal->DefaultValue != nullptr);
                    }
                }
            }
            std::vector<ParamSlot> Slots(OwnerTypeOrAliasSkeleton.Params.size());
            bool AllMatched = true;
            for (std::size_t I = 0U; I < CallArgs.size(); ++I)
            {
                std::size_t ParamIdx = I;
                if (CallArgs[I].Label.has_value())
                {
                    const auto It = std::ranges::find(FieldNames, *CallArgs[I].Label);
                    if (It == FieldNames.end())
                    {
                        AllMatched = false;
                        break;
                    }
                    ParamIdx = static_cast<std::size_t>(It - FieldNames.begin());
                }
                if (ParamIdx >= FieldTypes.size())
                {
                    AllMatched = false;
                    break;
                }
                hir::TypeId EffectiveTy = CallArgs[I].Type;
                if (CallArgs[I].IsUntypedInt)
                {
                    EffectiveTy = Session.typeTable().builtinComptimeInt();
                }
                else if (CallArgs[I].IsUntypedFloat)
                {
                    EffectiveTy = Session.typeTable().builtinComptimeFloat();
                }
                else if (CallArgs[I].IsNullPtr)
                {
                    EffectiveTy = Session.typeTable().builtinUntypedNullptr();
                }
                if (!unifyPatternWithType(OwnerTypeOrAliasSkeleton, FieldTypes[ParamIdx], EffectiveTy, true, true, Slots, false, CallScope, CallSource, CallArgs[I].Span))
                {
                    AllMatched = false;
                    break;
                }
            }
            DeductionResult TempRes;
            WhereCursor Cur;
            if (AllMatched && fillEmptyPackAndDefaults(OwnerTypeOrAliasSkeleton, false, Slots, true, CallSource, CallSpan, TempRes) && finalizeAndCheckWhere(OwnerTypeOrAliasSkeleton, Slots, {}, Cur, true, CallSource, CallSpan, TempRes))
            {
                AddSolution(std::move(TempRes.CanonicalArgs));
            }
        }

        // 4. Also check visible generic `extend` declarations targeting `Owner[...]` (with separate param substitution!).
        if (!IsCtorQuery)
        {
            const ModuleId CallerMod = Session.nameResolver().scope(CallScope).OwnerModule;
            if (const auto VisibleExt = Session.unwrapModuleLoad(Session.extendRegistry().visibleExtensionsFor(CallerMod, std::nullopt)))
            {
                for (const hir::DefId ExtDef : *VisibleExt)
                {
                    const ValidatedExtend* ValidExt = Session.findValidatedExtend(ExtDef);
                    if (ValidExt == nullptr || !ValidExt->IsGenericExtend || ValidExt->Template == nullptr || ValidExt->TargetPattern == nullptr)
                    {
                        continue;
                    }
                    const auto* ExtNamed = ast::dynCast<ast::NamedType>(ValidExt->TargetPattern);
                    if (ExtNamed == nullptr || ExtNamed->Segments.size() != 1U || ExtNamed->Segments[0].Suffixes.size() != 1U || ExtNamed->Segments[0].Suffixes[0].genericArgs() == nullptr || ExtNamed->Segments[0].name() == nullptr || !ExtNamed->Segments[0].name()->isIdentifier())
                    {
                        continue;
                    }
                    const core::Name ExtTargetName = ExtNamed->Segments[0].name()->identifier();
                    const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(ValidExt->Template->DefinitionScope, ExtTargetName, {}, 0U));
                    if (!Lookup || Lookup->Kind != LookupOutcomeKind::Decls || Lookup->Decls.empty() || Lookup->Decls.front() != OwnerTypeOrAliasSkeleton.TemplateDef)
                    {
                        continue;
                    }
                    // Deduce ValidExt->Template parameters from the extension method, then evaluate ExtTargetArgs in the deduced extend substitution scope to obtain OwnerTypeOrAliasSkeleton's arguments (supports non-1-to-1 patterns like `extend Pair[T, T]` or `extend Box[array[T, 4]]`).
                    const auto& ExtTargetArgs = *ExtNamed->Segments[0].Suffixes[0].genericArgs();
                    const auto* ExtAst = ast::dynCast<ast::ExtendDecl>(ValidExt->Template->AstDecl);
                    if (ExtAst == nullptr)
                    {
                        continue;
                    }
                    for (const ast::Decl* M : ExtAst->Members)
                    {
                        const auto* Fn = ast::dynCast<ast::FuncDecl>(M);
                        if (Fn == nullptr || !Fn->Name.isIdentifier() || Fn->Name.identifier() != TargetMemberName)
                        {
                            continue;
                        }
                        if (!Fn->modifiers().IsStatic && Fn->Receiver.has_value() && !CallArgs.empty() && CallArgs.front().Type.valid())
                        {
                            const auto& Info = Session.typeTable().get(CallArgs.front().Type);
                            if (Info.Kind == hir::SemTypeKind::NominalInstance && Info.NominalDef == OwnerTypeOrAliasSkeleton.TemplateDef && Info.InstanceKey && Info.InstanceKey->CanonicalArgs.size() == OwnerTypeOrAliasSkeleton.Params.size())
                            {
                                const auto Args = Info.InstanceKey->CanonicalArgs;
                                AddSolution(std::vector<hir::GenericArg>(Args.begin(), Args.end()));
                                continue;
                            }
                        }
                        TemplateSkeleton Combined = *ValidExt->Template;
                        Combined.AstDecl = Fn;
                        const std::size_t ExtParamCount = ValidExt->Template->Params.size();
                        if (Fn->modifiers().Template != nullptr)
                        {
                            for (const auto& MP : Fn->modifiers().Template->Params)
                            {
                                if (const auto* Normal = MP.normal(); Normal != nullptr && Normal->Name.isIdentifier())
                                {
                                    TemplateParamDesc Desc;
                                    Desc.Name = Normal->Name.identifier();
                                    Desc.ValueParamTypeAst = Normal->Type;
                                    if (Normal->Type)
                                    {
                                        std::unordered_set<core::Name> OuterNames;
                                        for (const auto& Param : Combined.Params)
                                        {
                                            OuterNames.insert(Param.Name);
                                        }
                                        Desc.TypeIsDependent = typeMentionsAnyName(Normal->Type, OuterNames);
                                        if (!Desc.TypeIsDependent)
                                        {
                                            Desc.ResolvedValueParamType = Types.resolveTypeNode(Normal->Type, ValidExt->Template->DefinitionScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
                                        }
                                        Desc.IsTypeParam = !Desc.TypeIsDependent && Desc.ResolvedValueParamType == Session.typeTable().builtinMetaType();
                                    }
                                    Desc.IsPack = Normal->IsPack;
                                    Desc.HasDefault = Normal->DefaultValue != nullptr;
                                    Desc.DefaultArgAst = Normal->DefaultValue;
                                    Desc.Span = MP.Span;
                                    Combined.Params.push_back(std::move(Desc));
                                }
                            }
                        }
                        const std::span<const CallArgCandidateView> EffectiveArgs = (!Fn->modifiers().IsStatic && Fn->Receiver.has_value() && !CallArgs.empty()) ? CallArgs.subspan(1U) : CallArgs;
                        auto ExtDeduced = deduceForCall(Combined, HasExplicitMethodArgs, ExplicitMethodArgs, EffectiveArgs, CallScope, true, false, CallSource, CallSpan, nullptr, ExtParamCount);
                        if (!ExtDeduced.succeeded() || ExtDeduced.CanonicalArgs.size() < ExtParamCount)
                        {
                            continue;
                        }
                        std::vector<ParamSlot> ExtSlots(ExtParamCount);
                        for (std::size_t I = 0U; I < ExtParamCount; ++I)
                        {
                            ExtSlots[I].Bound = ExtDeduced.CanonicalArgs[I];
                        }
                        const ScopeId ExtSubstScope = buildSubstScope(*ValidExt->Template, ExtSlots);
                        std::vector<ParamSlot> OwnerSlots(OwnerTypeOrAliasSkeleton.Params.size());
                        bool OwnerPackLocked = false;
                        DeductionResult OwnerRes;
                        WhereCursor OwnerCur;
                        if (bindExplicitArgs(OwnerTypeOrAliasSkeleton, ExtTargetArgs, ExtSubstScope, OwnerSlots, OwnerPackLocked, true, CallSource, CallSpan, OwnerRes) && fillEmptyPackAndDefaults(OwnerTypeOrAliasSkeleton, true, OwnerSlots, true, CallSource, CallSpan, OwnerRes) && finalizeAndCheckWhere(OwnerTypeOrAliasSkeleton, OwnerSlots, {}, OwnerCur, true, CallSource, CallSpan, OwnerRes))
                        {
                            AddSolution(std::move(OwnerRes.CanonicalArgs));
                        }
                    }
                }
            }
        }

        if (Solutions.size() == 1U)
        {
            Result.CanonicalArgs = std::move(Solutions.front());
            Result.Failure = DeductionFailureKind::None;
            return Result;
        }

        Result.Failure = DeductionFailureKind::HardError;
        const std::string_view Sym = OwnerHdr->Name != core::NAME_None ? core::NamePool::instance().text(OwnerHdr->Name) : "<template>";
        Session.diagEmitter().reportError<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(CallSource, CallSpan, Sym, Solutions.empty() ? "could not deduce outer template arguments" : "ambiguous outer template argument deduction");
        return Result;
    }
} // namespace ink::sema
