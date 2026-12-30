#include "ink/sema/check/type_checker.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <unordered_map>

namespace ink::sema
{
    bool TypeChecker::checkTupleBinding(const frontend::ast::VarDecl& Decl, const frontend::ast::VarBinding& Binding, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::uint32_t StmtOrder, std::vector<const hir::HirStmt*>& OutStmts, const CheckedExprResult* IteratorItem)
    {
        namespace ast = frontend::ast;
        auto& Table = Session.typeTable();
        auto& Builder = *Active->Builder;
        const bool Mutable = Decl.Mutability == ast::MutabilityKind::Var;
        const bool Comptime = Decl.modifiers().IsComptime;
        auto& Diags = Session.diagEmitter();
        const auto Invalid = [&](core::SourceRange Where, std::string_view Expected, std::string_view Actual)
        {
            Diags.reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, Where, Expected, Actual);
            return false;
        };
        std::optional<hir::TypeId> Expected;
        if (Binding.Type)
        {
            Expected = Types.resolveTypeNode(Binding.Type, CurrentScope, {}, Mutable ? TypePositionKind::LocalVar : TypePositionKind::LocalConst, nullptr, Comptime || Active->IsComptimeOnly);
            INK_RETURN_IF(*Expected == Table.builtinError(), false);
            if (Table.get(*Expected).Kind == hir::SemTypeKind::Reference)
            {
                Diags.reportError<core::DiagnosticKind::SemaInvalidReferenceTypePosition>(Active->Source, Binding.Type->getSourceRange(), formatTypeName(Session, *Expected), "tuple binding");
                return false;
            }
        }
        INK_RETURN_IF(!Binding.Init && !IteratorItem, Invalid(Binding.Span, "tuple initializer", "missing initializer"));
        auto Value = IteratorItem ? *IteratorItem : checkExpr(Binding.Init, CurrentScope, Expected);
        INK_RETURN_IF(Value.isError(), false);
        Value = finalizeUntypedOrConvert(std::move(Value), Expected, IteratorItem ? Binding.Span : Binding.Init->getSourceRange());
        INK_RETURN_IF(Value.isError() || !Value.expression(), false);
        INK_RETURN_IF(Table.get(Value.Type).Kind != hir::SemTypeKind::Tuple, Invalid(Binding.Target->Span, "tuple", formatTypeName(Session, Value.Type)));
        INK_RETURN_IF(Comptime && !requireConstant(Value, Binding.Span, "tuple initializer"), false);
        INK_RETURN_IF(!Comptime && Session.typeTable().requiresTargetLayout(Value.Type) && !Layouts.computeLayout(Value.Type, Active->Source, Binding.Span), false);

        // Keep the single evaluated source in a child scope. Named and anonymous
        // destinations are declared in the enclosing scope and outlive it.
        const bool Owned = Value.Category == hir::PlaceCategory::Rvalue;
        const auto Scope = Comptime ? hir::CleanupScopeId{} : Builder.pushCleanupScope(IteratorItem ? Active->CurrentCleanup : CurrentCleanup);
        std::vector<const hir::HirStmt*> Statements;
        hir::LocalSlotId Host;
        const hir::HirExpr* Root = nullptr;
        std::vector<hir::PartialMovePath> Moved;
        if (!Comptime)
        {
            const auto HostType = Owned ? Value.Type : Table.internReference(Value.Type, hir::Qualifier::Const);
            Host = Builder.allocateSlot({.Kind = hir::LocalSlotKind::StmtTemporary, .Type = HostType, .Mutability = hir::Qualifier::Const, .BindingKind = Owned ? hir::SlotBindingKind::Value : hir::SlotBindingKind::Reference, .Span = Binding.Span, .DeclarationScope = Scope});
            const auto* Init = Owned ? Value.expression() : Builder.buildBindRef(Value.expression(), hir::Qualifier::Const, HostType, Binding.Span);
            Statements.push_back(Builder.buildSlotInit(Host, Init, statementTemporaries(Init), Binding.Span));
            Root = Builder.buildSlotRef(Host, HostType, hir::PlaceCategory::ConstPlace, Binding.Span);
            if (!Owned)
            {
                Root = Builder.buildDeref(Root, Value.Type, hir::PlaceCategory::ConstPlace, Binding.Span);
            }
        }

        struct Component
        {
                hir::TypeId Type;
                const hir::HirExpr* Place = nullptr;
                std::optional<hir::ConstValId> Constant;
                std::vector<hir::PartialMoveStep> Path;
        };
        const auto Project = [&](const Component& Base, std::uint32_t Index, core::SourceRange Span)
        {
            Component Part{.Type = Table.get(Base.Type).TupleElements[Index], .Path = Base.Path};
            Part.Path.push_back({.FieldOrTupleOrdinal = Index});
            if (Comptime)
            {
                const auto Item = Session.constValPool().get(*Base.Constant).Elements[Index];
                Part.Constant = Session.constValPool().intern(Item);
            }
            else
            {
                Part.Place = Builder.buildTupleElement(Base.Place, Index, Part.Type, hir::PlaceCategory::ConstPlace, hir::PackedAccess::Aligned, Span);
            }
            return Part;
        };
        const auto Read = [&](const Component& Item, core::SourceRange Span) -> const hir::HirExpr*
        {
            INK_RETURN_IF(Comptime, nullptr);
            const auto& Type = Table.get(Item.Type);
            INK_RETURN_IF(Type.Kind == hir::SemTypeKind::Reference, Item.Place);
            if (Owned && !Item.Path.empty() && !hir::hasTypeFlag(Type.Flags, hir::TypeFlags::IsNonMovable))
            {
                const auto* Move = Builder.buildMoveSlot(Host, Item.Type, Span, Item.Path);
                Moved.push_back({hir::cast<hir::HirMoveSlotExpr>(Move)->PartialMovePath});
                return Move;
            }
            CheckedExprResult Source;
            Source.Type = Item.Type;
            Source.Payload = Item.Place;
            Source.Category = Item.Place->category();
            return initializeOwnedValue(Source, Span);
        };

        std::unordered_map<core::Name, core::SourceRange> Names;
        const auto Bind = [&](const Component& Item, core::Name Name, core::SourceRange Span)
        {
            if (Name != core::NAME_None)
            {
                const auto [It, Inserted] = Names.emplace(Name, Span);
                if (!Inserted)
                {
                    const core::DiagnosticRelatedInformation Previous{core::DiagnosticRelatedKind::PreviousDeclaration, Active->Source, It->second, {}};
                    Diags.emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(Active->Source, Span, {&Previous, 1U}, core::NamePool::instance().text(Name));
                    return false;
                }
            }
            if (Table.get(Item.Type).Kind == hir::SemTypeKind::Reference)
            {
                INK_RETURN_IF(Name == core::NAME_None, true);
                if (Mutable)
                {
                    Diags.reportError<core::DiagnosticKind::SemaInvalidReferenceTypePosition>(Active->Source, Span, formatTypeName(Session, Item.Type), "mutable tuple binding");
                    return false;
                }
            }
            const auto* Init = Read(Item, Span);
            INK_RETURN_IF(!Comptime && !Init, false);
            return publishLocal(Decl, CurrentScope, CurrentCleanup, StmtOrder, Name, Span, Span, Item.Type, Init, true, Item.Constant, Statements);
        };
        const auto Match = [&, &Session = Session, &Layouts = Layouts, &Active = Active](this auto&& Self, const ast::BindingTarget& Target, const Component& Base) -> bool
        {
            if (const auto* Name = Target.name())
            {
                return Bind(Base, Name->identifier(), Name->Span);
            }
            const auto& Type = Table.get(Base.Type);
            INK_RETURN_IF(Type.Kind != hir::SemTypeKind::Tuple, Invalid(Target.Span, "nested tuple", formatTypeName(Session, Base.Type)));
            const auto Items = Target.elements();
            const auto Count = Type.TupleElements.size();
            const auto Rests = static_cast<std::size_t>(std::ranges::count_if(Items, &ast::TupleBindingItem::isRest));
            INK_RETURN_IF(Rests > 1U || Count < Items.size() - Rests || (!Rests && Count != Items.size()), Invalid(Target.Span, "matching tuple pattern", formatTypeName(Session, Base.Type)));
            std::uint32_t Next = 0U;
            for (const auto& Item : Items)
            {
                if (const auto* Rest = Item.rest())
                {
                    const auto End = Next + Count - (Items.size() - 1U);
                    if (!Rest->Name)
                    {
                        Next = static_cast<std::uint32_t>(End);
                        continue;
                    }
                    std::vector<hir::TypeId> Elements;
                    std::vector<const hir::HirExpr*> Values;
                    std::vector<ComptimeValue> Constants;
                    for (; Next < End; ++Next)
                    {
                        const auto Part = Project(Base, Next, Item.Span);
                        Elements.push_back(Part.Type);
                        if (Comptime)
                        {
                            Constants.push_back(Session.constValPool().get(*Part.Constant));
                        }
                        else
                        {
                            const auto* Init = Read(Part, Item.Span);
                            INK_RETURN_IF(!Init, false);
                            Values.push_back(Init);
                        }
                    }
                    Component Tuple{.Type = Table.internTuple(Elements)};
                    if (Comptime)
                    {
                        Tuple.Constant = Session.constValPool().intern(ComptimeValue::makeAggregate(Tuple.Type, std::move(Constants)));
                    }
                    else
                    {
                        INK_RETURN_IF(Session.typeTable().requiresTargetLayout(Tuple.Type) && !Layouts.computeLayout(Tuple.Type, Active->Source, Item.Span), false);
                        Tuple.Place = Builder.buildConstruct({.ConstructedType = Tuple.Type}, {}, Values, {}, Item.Span);
                    }
                    INK_RETURN_IF(!Bind(Tuple, Rest->Name->identifier(), Rest->Name->Span), false);
                }
                else
                {
                    INK_RETURN_IF(!Item.subTarget() || !Self(*Item.subTarget(), Project(Base, Next++, Item.Span)), false);
                }
            }
            return true;
        };
        INK_RETURN_IF(!Match(*Binding.Target, Component{Value.Type, Root, Value.ConstValue, {}}), false);
        if (!Comptime)
        {
            if (Owned && !hir::hasTypeFlag(Table.get(Value.Type).Flags, hir::TypeFlags::HasTrivialDrop))
            {
                Builder.registerCleanupAction(Scope, {.Kind = Moved.empty() ? hir::CleanupActionKind::DropSlotUnconditional : hir::CleanupActionKind::DropSlotWithPartialExclusion, .TargetSlot = Host, .PartialMoveExclusions = Moved, .Source = Active->Source, .Span = Binding.Span, .Origin = Builder.currentOrigin()});
            }
            OutStmts.push_back(Builder.buildBlock(Scope, Statements, Binding.Span));
        }
        return true;
    }
} // namespace ink::sema
