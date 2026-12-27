#ifndef INK_TESTCASE_SEMA_COROUTINE_ITERATION_HELPERS_H
#define INK_TESTCASE_SEMA_COROUTINE_ITERATION_HELPERS_H

#include "coroutine_test_helpers.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/comptime/comptime_value.h"

#include <vector>

namespace ink::sema::test
{
    // Prebind the concrete std.builtin specialization. The untagged union
    // owns no implicit cleanup. Only an engaged optional destroys its item.
    // Sema generates next(), the polling sites and the user bodies from source.
    inline bool bindCoroutineIteration(SemaSession& Session, ModuleId Module, hir::TypeId Element)
    {
        auto& Types = Session.typeTable();
        auto& Items = Session.wellKnownItems();
        INK_RETURN_IF(!Items.tryGet(WellKnownItemKind::TaskType) && !bindCoroutineTemplates(Session, Module), false);
        const auto* Source = Session.getSourceModule(Module);
        const auto SourceId = Source->sourceId();
        const core::SourceRange Span{};
        // The constructors are overloads. Their declaration order disambiguates
        // stable keys even though imported synthetic declarations lack tokens.
        std::uint32_t ExpandedOrder = 0U;
        const auto Declare = [&](hir::DefId Owner, SemDeclKind Kind, std::string_view Name)
        {
            return Session.allocateDefId(Module, {.OwnerDef = Owner, .LexicalScope = Source->rootScope(), .Kind = Kind, .Name = core::NamePool::instance().intern(Name), .Visibility = frontend::ast::VisibilityKind::Public, .IsTemplate = true, .IsSynthesized = true, .ExpandedOrder = ExpandedOrder++, .Origin = {.Source = SourceId}});
        };
        const auto Generator = Items.require(WellKnownItemKind::AsyncGeneratorType);
        const auto Next = Declare(Generator, SemDeclKind::Method, "next");
        INK_RETURN_IF(!Items.bind(WellKnownItemKind::AsyncGeneratorNext, Next), false);
        const auto Template = Declare(Source->moduleDef(), SemDeclKind::Struct, "optional");
        INK_RETURN_IF(!Items.bind(WellKnownItemKind::OptionalType, Template), false);
        const auto Arg = hir::GenericArg::makeType(Element);
        const auto StorageDef = Declare(Source->moduleDef(), SemDeclKind::Union, "OptionalStorage");
        const auto Storage = Types.internNominalInstance(StorageDef, {.TemplateDef = StorageDef, .CanonicalArgs = {&Arg, 1U}}, hir::TypeFlags::HasTrivialDrop);
        const auto Optional = Types.internNominalInstance(Template, {.TemplateDef = Template, .CanonicalArgs = {&Arg, 1U}}, hir::TypeFlags::None);
        const auto* Key = Types.get(Optional).InstanceKey;
        const auto Field = [&](hir::TypeId Owner, std::string_view Name, hir::TypeId Type)
        {
            return hir::FieldMeta{.FieldDef = Declare(Types.get(Owner).NominalDef, SemDeclKind::Field, Name), .OwnerType = Owner, .Name = core::NamePool::instance().intern(Name), .FieldType = Type};
        };
        const auto Bool = Types.builtinBool();
        const auto Byte = Types.builtinInt(8U, hir::Signedness::Unsigned);
        const std::array Members{Field(Storage, "empty", Byte), Field(Storage, "item", Element)};
        const std::array Fields{Field(Optional, "storage", Storage), Field(Optional, "engaged", Bool)};
        const auto Drop = Declare(Template, SemDeclKind::DeinitMethod, "__deinit__");
        Session.storeNominalInfo(Storage, {.Type = Storage, .Fields = Members});
        Session.storeNominalInfo(Optional, {.Type = Optional, .Fields = Fields, .LayerDeinit = {Drop, Key}, .HasUserConstructor = true, .HasUserDeinit = true});

        const auto Build = [&](SemDeclKind Kind, bool WithValue, std::string_view Name)
        {
            const bool Constructor = Kind == SemDeclKind::Constructor;
            const bool Destructor = Kind == SemDeclKind::DeinitMethod;
            const auto Def = Destructor ? Drop : Declare(Template, Kind, Name);
            const bool Mutable = Constructor || Destructor || WithValue;
            const auto Receiver = Types.internReference(Optional, Mutable ? hir::Qualifier::Mut : hir::Qualifier::Const);
            const auto Return = Constructor || Destructor ? Types.builtinVoid() : WithValue ? Element
                                                                                            : Bool;
            SemFunctionDetail Detail;
            Detail.HasBody = true;
            Detail.Signature.HasReceiver = true;
            Detail.Signature.ReceiverIsMutRef = Mutable;
            Detail.Signature.ReceiverIsConstRef = !Mutable;
            auto& Signature = Detail.Signature.CanonicalSig;
            Signature.ReceiverType = Receiver;
            Signature.ReturnType = Return;
            const std::array Params{hir::SemFuncParam{Element}};
            if (Constructor && WithValue)
            {
                Signature.Params = Params;
                Detail.Signature.Params.push_back({.Name = Members.back().Name, .Type = Element, .Span = Span});
            }
            Session.storeFunctionDetail(Def, std::move(Detail), Key);
            hir::HirBuilder Builder(Session.hirArena(), Types);
            const auto Parameters = Builder.beginFunction({.OwnerDef = Def, .InstanceKey = Key, .Signature = Session.findFunctionDetail(Def, Key)->Signature.CanonicalSig, .Source = SourceId, .Span = Span});
            const auto Scope = Builder.pushCleanupScope(Parameters);
            const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ReceiverSelf, .Type = Receiver, .BindingKind = hir::SlotBindingKind::Reference, .DeclarationScope = Parameters});
            const auto Category = Mutable ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace;
            const auto* Self = Builder.buildDeref(Builder.buildSlotRef(Slot, Receiver, hir::PlaceCategory::ConstPlace, Span), Optional, Category, Span);
            const auto* Data = Builder.buildFieldAccess(Self, 0U, Storage, Category, hir::PackedAccess::Aligned, Span);
            const auto* Engaged = Builder.buildFieldAccess(Self, 1U, Bool, Category, hir::PackedAccess::Aligned, Span);
            const auto* Value = Builder.buildFieldAccess(Data, 1U, Element, Category, hir::PackedAccess::Aligned, Span);
            std::vector<const hir::HirStmt*> Body;
            const hir::HirExpr* Result = nullptr;
            const auto Initialize = [&](const hir::HirExpr* Place, const hir::HirExpr* Init)
            {
                return Builder.buildAssign(hir::AssignmentMode::FirstOrRebuildInit, Place, Init, Init->type(), {.Init = hir::AssignmentInitKind::Direct}, {}, Span);
            };
            const auto Reset = [&]()
            {
                const auto Zero = Session.constValPool().intern(ComptimeValue::makeUnsignedInt(Byte, *core::IntegerBits::fromUnsigned(8U, 0U)));
                const auto* Empty = Builder.buildFieldAccess(Data, 0U, Byte, Category, hir::PackedAccess::Aligned, Span);
                return Initialize(Empty, Builder.buildConstVal(Zero, Byte, hir::PlaceCategory::Rvalue, Span));
            };
            if (Destructor)
            {
                const auto Live = Builder.pushCleanupScope(Scope);
                const auto* Destroy = Builder.buildExprStmt(Builder.buildExplicitDeinit(Value, Span), {}, Span);
                Body.push_back(Builder.buildIf(Engaged, {}, Builder.buildBlock(Live, std::array{Destroy, Reset()}, Span), nullptr, Span));
            }
            else if (!Mutable)
            {
                Result = Engaged;
            }
            else
            {
                if (Constructor && WithValue)
                {
                    const auto Item = Builder.allocateSlot({.Kind = hir::LocalSlotKind::Param, .Type = Element, .DeclarationScope = Parameters});
                    Body.push_back(Initialize(Value, Builder.buildMoveSlot(Item, Element, Span)));
                }
                else
                {
                    if (!Constructor)
                    {
                        const auto Failure = Builder.pushCleanupScope(Scope);
                        const auto* Trap = Builder.buildExprStmt(Builder.buildTrap(hir::HirTrapKind::CheckCastFailed, Types.builtinVoid(), Span), {}, Span);
                        Body.push_back(Builder.buildIf(Builder.buildUnaryArith(hir::HirUnaryOpKind::LogicalNot, Engaged, Bool, Span), {}, Builder.buildBlock(Failure, std::array{Trap}, Span), nullptr, Span));
                        const auto Item = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = Element, .DeclarationScope = Scope});
                        Body.push_back(Builder.buildSlotInit(Item, Builder.buildMovePlace(Value, Element, Span), {}, Span));
                        Result = Builder.buildMoveSlot(Item, Element, Span);
                    }
                    Body.push_back(Reset());
                }
                const auto Literal = Session.constValPool().intern(ComptimeValue::makeBool(Bool, Constructor && WithValue));
                Body.push_back(Initialize(Engaged, Builder.buildConstVal(Literal, Bool, hir::PlaceCategory::Rvalue, Span)));
            }
            Body.push_back(Builder.buildReturn(Scope, Result, {}, Span));
            const auto* Root = Builder.buildBlock(Scope, Body, Span);
            Session.registerLoweredBody({Def, Key}, Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Root)));
        };
        Build(SemDeclKind::Constructor, false, "__construct__");
        Build(SemDeclKind::Constructor, true, "__construct__");
        Build(SemDeclKind::Method, false, "hasValue");
        Build(SemDeclKind::Method, true, "take");
        Build(SemDeclKind::DeinitMethod, false, "__deinit__");
        return true;
    }
} // namespace ink::sema::test

#endif
