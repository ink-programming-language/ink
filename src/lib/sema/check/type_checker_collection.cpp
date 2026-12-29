#include "ink/sema/check/type_checker.h"
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "type_checker_diagnostics.h"

#include <array>
#include <vector>

namespace ink::sema
{
    namespace
    {
        struct ResolvedBuilderMethod
        {
                hir::DefId Def;
                const hir::MonomorphKey* Instance = nullptr;
                const SemFunctionDetail* Detail = nullptr;
        };

        struct BuilderProtocol
        {
                ResolvedBuilderMethod Factory;
                ResolvedBuilderMethod Insert;
                ResolvedBuilderMethod Finish;
                hir::TypeId BuilderType;
                const hir::SemFuncSig* InsertSignature = nullptr;
        };

        struct LiteralStep
        {
                std::array<CheckedExprResult, 2> Values;
                core::SourceRange Span;
                std::uint64_t Count = 1U;
                bool Spread = false;
        };
    } // namespace

    // Resolve the three protocol methods once. The builder is a local of the
    // implicit block and finish is its result, so the caller's destination is
    // initialized before the builder's scope ends.
    CheckedExprResult TypeChecker::checkBuilderLiteral(const frontend::ast::Expr& Expr, ScopeId Scope, hir::TypeId Target)
    {
        namespace ast = frontend::ast;
        const auto Span = Expr.getSourceRange();
        auto& Table = Session.typeTable();
        const auto Err = CheckedExprResult::error(Table.builtinError());
        const auto Size = Table.builtinSizeInt(hir::Signedness::Unsigned);
        const auto Width = hir::integerBitWidth(Table.get(Size), Session.target());
        const auto Maximum = Session.target().maximumPointerSizeValue();
        const auto Protocol = [&](bool Map) -> std::optional<BuilderProtocol>
        {
            const auto Method = [&](hir::TypeId Owner, ProtocolMethod Id) -> ResolvedBuilderMethod
            {
                const auto Name = protocolName(Id);
                const auto Family = protocolFamily(Id);
                const bool Static = Family == ProtocolFamily::Factory;
                const auto Arity = collectionMethodArity(Family);
                CheckedExprResult Base;
                Base.Type = Owner;
                Base.Category = hir::PlaceCategory::MutablePlace;
                const auto Candidates = lookupMethods(Base, core::NamePool::instance().intern(Name), Span, Static);
                INK_RETURN_IF(Candidates.size() != 1U, {});
                const hir::DefId CandDef = Candidates.front();
                const hir::MonomorphKey* OwnerInst = Table.get(Owner).InstanceKey;
                const hir::MonomorphKey* MethodInst = nullptr;
                const SemFunctionDetail* Detail = nullptr;
                if (OwnerInst != nullptr && Instantiator != nullptr)
                {
                    MethodInst = OwnerInst;
                    auto InstSig = Instantiator->instantiateFunctionSignature(CandDef, *MethodInst, Active->OwnerModule, Active->Source, Span, true);
                    INK_RETURN_IF(!InstSig.has_value() || *InstSig == nullptr, {});
                    Detail = *InstSig;
                }
                else
                {
                    Detail = Session.findFunctionDetail(CandDef);
                }
                INK_RETURN_IF(!Detail || (Detail->IsComptimeOnly && !Active->IsComptimeOnly), {});
                const auto& Sig = Detail->Signature;
                INK_RETURN_IF(Sig.HasReceiver == Static || (!Static && !Sig.ReceiverIsMutRef) || Sig.CanonicalSig.IsCVariadic || Sig.Params.size() != Arity, {});
                for (const auto& Param : Sig.Params)
                {
                    const auto& Arg = Table.get(Param.Type);
                    INK_RETURN_IF(Param.DefaultAst || Param.IsPack || Param.IsForward || (Arg.Kind == hir::SemTypeKind::Reference && !Arg.IsConstQual), {});
                }
                return ResolvedBuilderMethod{CandDef, MethodInst, Detail};
            };
            BuilderProtocol Result;
            Result.Factory = Method(Target, Map ? ProtocolMethod::MapBuilder : ProtocolMethod::ListBuilder);
            INK_RETURN_IF(!Result.Factory.Def.valid() || Result.Factory.Detail == nullptr, std::nullopt);
            const auto& Factory = Result.Factory.Detail->Signature.CanonicalSig;
            Result.BuilderType = Factory.ReturnType;
            INK_RETURN_IF(Factory.Params[0].Type != Size || !Session.layoutTable().findNominalInfo(Result.BuilderType), std::nullopt);
            Result.Insert = Method(Result.BuilderType, Map ? ProtocolMethod::MapInsert : ProtocolMethod::ListPush);
            Result.Finish = Method(Result.BuilderType, Map ? ProtocolMethod::MapFinish : ProtocolMethod::ListFinish);
            INK_RETURN_IF(!Result.Insert.Def.valid() || !Result.Finish.Def.valid() || Result.Insert.Detail == nullptr || Result.Finish.Detail == nullptr, std::nullopt);
            Result.InsertSignature = &Result.Insert.Detail->Signature.CanonicalSig;
            INK_RETURN_IF(Result.InsertSignature->ReturnType != Table.builtinVoid() || Result.Finish.Detail->Signature.CanonicalSig.ReturnType != Target, std::nullopt);
            return Result;
        };
        const auto* Dict = ast::dynCast<ast::MapLiteralExpr>(&Expr);
        const auto* Pure = ast::dynCast<ast::UnresolvedSpreadCollectionExpr>(&Expr);
        const auto List = Dict ? std::nullopt : Protocol(false);
        const auto Map = Dict || Pure ? Protocol(true) : std::nullopt;
        INK_RETURN_IF(List && Map, errorExpr<core::DiagnosticKind::SemaCollectionLiteralProtocolAmbiguous>(Span, formatTypeName(Session, Target)));
        INK_RETURN_IF(!List && !Map && Session.diagEmitter().inSfinaeTrap(), errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Span, formatTypeName(Session, Target), "collection literal"));
        INK_RETURN_IF(!List && !Map, errorExpr<core::DiagnosticKind::SemaIterOrCollectionProtocolInvalid>(Span, protocolName(Dict ? ProtocolMethod::MapBuilder : ProtocolMethod::ListBuilder), "expected unique accessible builder, insertion and finish methods"));
        const auto& Selected = List ? *List : *Map;
        const auto Params = Selected.InsertSignature->Params;
        const auto Expected = [&](std::size_t I)
        {
            const auto Type = Params[I].Type;
            const auto& Entry = Table.get(Type);
            return Entry.Kind == hir::SemTypeKind::Reference ? Entry.ElementType : Type;
        };
        // Capacity is needed by the first call, but each source expression is
        // kept unevaluated in its own step until that point in the emitted HIR.
        std::vector<LiteralStep> Steps;
        std::uint64_t Capacity = 0U;
        const auto Append = [&](const ast::Expr* Key, const ast::Expr* Value, bool Spread, std::uint64_t Count, core::SourceRange Range)
        {
            auto& Step = Steps.emplace_back();
            Step.Span = Range;
            Step.Spread = Spread;
            if (Spread)
            {
                auto& Source = Step.Values[0];
                Source = checkExpr(Value, Scope, std::nullopt);
                INK_RETURN_IF(Source.isError(), false);
                const auto& Array = Table.get(Source.Type);
                if (Array.Kind != hir::SemTypeKind::Array)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaCollectionSpreadNoExpectedType>(Active->Source, Range);
                    return false;
                }
                if (!List)
                {
                    // Map spread accepts a fixed array of 2-tuples `array[tuple[K, V], N]`.
                    const auto& ElemTy = Table.get(Array.ElementType);
                    if (ElemTy.Kind != hir::SemTypeKind::Tuple || ElemTy.TupleElements.size() != 2U)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaCollectionSpreadNoExpectedType>(Active->Source, Range);
                        return false;
                    }
                }
                Count = Array.ArrayCount;
            }
            else
            {
                for (std::size_t I = 0; I < Params.size(); ++I)
                {
                    const auto* Operand = Key && I == 0U ? Key : Value;
                    const auto Element = Expected(I);
                    auto Item = checkExpr(Operand, Scope, Element, ExprUse::Argument);
                    Item = finalizeUntypedOrConvert(std::move(Item), Element, Operand->getSourceRange());
                    INK_RETURN_IF(Item.isError() || !Item.expression(), false);
                    Step.Values[I] = std::move(Item);
                }
            }
            if (Count > Maximum - Capacity)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaCollectionCapacityOverflow>(Active->Source, Range);
                return false;
            }
            Step.Count = Count;
            Capacity += Count;
            return true;
        };
        if (const auto* Repeated = ast::dynCast<ast::ArrayRepeatExpr>(&Expr))
        {
            const auto Count = [&]()
            {
                const ScopedValue Comptime(Active->IsComptimeOnly, true);
                return evaluateConstantValue(Repeated->Count, Scope, Size, true);
            }();
            INK_RETURN_IF(!Count, Err);
            const auto Length = Session.constValPool().get(*Count).intValue().tryGetUInt64();
            INK_RETURN_IF(!Length || !Append(nullptr, Repeated->Value, false, *Length, Repeated->Value->getSourceRange()), Err);
        }
        else if (Dict)
        {
            for (const auto& Entry : Dict->Entries)
            {
                const auto* Pair = Entry.keyValue();
                INK_RETURN_IF(!Append(Pair ? Pair->Key : nullptr, Pair ? Pair->Value : Entry.spread()->Value, !Pair, 1U, Entry.Span), Err);
            }
        }
        else if (Pure)
        {
            for (const auto& Spread : Pure->Spreads)
            {
                INK_RETURN_IF(!Append(nullptr, Spread.Value, true, 1U, Spread.Span), Err);
            }
        }
        else
        {
            for (const auto& Item : ast::cast<ast::ArrayLiteralExpr>(&Expr)->Elements)
            {
                INK_RETURN_IF(!Append(nullptr, Item.Value, Item.IsPackExpansion, 1U, Item.Span), Err);
            }
        }

        auto& Builder = *Active->Builder;
        const auto BodyScope = Builder.pushCleanupScope(Active->CurrentCleanup);
        std::vector<const hir::HirStmt*> Body;
        const auto Number = [&](std::uint64_t Value)
        {
            const auto Id = Session.constValPool().intern(ComptimeValue::makeUnsignedInt(Size, *core::IntegerBits::fromUnsigned(Width, Value)));
            return Builder.buildConstVal(Id, Size, hir::PlaceCategory::Rvalue, Span);
        };
        const auto Call = [&](const ResolvedBuilderMethod& Method, const hir::HirExpr* Receiver, std::span<const hir::HirExpr* const> Values, core::SourceRange Site)
        {
            const auto* Detail = Method.Detail;
            const auto& Sig = Detail->Signature.CanonicalSig;
            const auto* Self = Receiver ? Builder.buildBindRef(Receiver, hir::Qualifier::Mut, Sig.ReceiverType, Site) : nullptr;
            const std::array Order{0U, 1U};
            enqueueIfInstantiated(Method.Def, Method.Instance, Site);
            hir::HirCallDesc Desc;
            Desc.Target = hir::HirDirectCallTarget{Method.Def, Method.Instance, Self};
            Desc.OrderedEvalArgs = Values;
            Desc.ParamToEvalOrderMap = {Order.data(), Values.size()};
            Desc.ResultType = Sig.ReturnType;
            Desc.Span = Site;
            Desc.IsNoReturn = Detail->IsNoReturn;
            return Builder.buildCall(Desc);
        };
        const auto Storage = Builder.allocateSlot({.Kind = hir::LocalSlotKind::LocalVar, .Type = Selected.BuilderType, .Mutability = hir::Qualifier::Mut, .Span = Span, .DeclarationScope = BodyScope});
        const std::array CapacityArg{Number(Capacity)};
        Body.push_back(Builder.buildSlotInit(Storage, Call(Selected.Factory, nullptr, CapacityArg, Span), {}, Span));
        registerSlotDrop(Storage, Selected.BuilderType, BodyScope, Span);
        const auto* Receiver = Builder.buildSlotRef(Storage, Selected.BuilderType, hir::PlaceCategory::MutablePlace, Span);
        const auto Push = [&](const LiteralStep& Step) -> const hir::HirStmt*
        {
            std::array<const hir::HirExpr*, 2> Args{};
            for (std::size_t I = 0; I < Params.size(); ++I)
            {
                const auto& Value = Step.Values[I];
                const auto Range = Value.expression()->span();
                const auto Param = Params[I].Type;
                Args[I] = Table.get(Param).Kind == hir::SemTypeKind::Reference ? bindReference(Value, Param, ReferenceUse::Argument, Range) : initializeOwnedValue(Value, Range);
                INK_RETURN_IF(!Args[I], nullptr);
            }
            const auto* Insert = Call(Selected.Insert, Receiver, {Args.data(), Params.size()}, Step.Span);
            return Builder.buildExprStmt(Insert, {}, Step.Span);
        };

        for (auto& Step : Steps)
        {
            if (Step.Count == 1U && !Step.Spread)
            {
                const auto* Insert = Push(Step);
                INK_RETURN_IF(!Insert, Err);
                Body.push_back(Insert);
                continue;
            }
            // The operand of a repeat is initialized or located before the
            // loop. A reference preserves a persistent source's exact identity.
            auto& Source = Step.Values.front();
            const auto Range = Step.Span;
            const auto SourceScope = Builder.pushCleanupScope(BodyScope);
            std::vector<const hir::HirStmt*> Sequence;
            const bool IsMapSpread = Step.Spread && !List;
            const auto& SrcArrayInfo = Table.get(Source.Type);
            bool ConsumesArray = false;
            if (Step.Spread && Source.Category == hir::PlaceCategory::Rvalue)
            {
                if (IsMapSpread)
                {
                    const auto& PairInfo = Table.get(SrcArrayInfo.ElementType);
                    const bool KeyByVal = Table.get(Params[0].Type).Kind != hir::SemTypeKind::Reference && PairInfo.TupleElements[0] == Expected(0);
                    const bool ValByVal = Table.get(Params[1].Type).Kind != hir::SemTypeKind::Reference && PairInfo.TupleElements[1] == Expected(1);
                    ConsumesArray = KeyByVal && ValByVal;
                }
                else
                {
                    ConsumesArray = Table.get(Params[0].Type).Kind != hir::SemTypeKind::Reference && SrcArrayInfo.ElementType == Expected(0);
                }
            }
            if (ConsumesArray)
            {
                // Every element transfers to an insertion parameter. No second
                // aggregate cleanup may run after those transfers.
                const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::StmtTemporary, .Type = Source.Type, .Span = Range, .DeclarationScope = SourceScope});
                Sequence.push_back(Builder.buildSlotInit(Slot, Source.expression(), {}, Range));
                Source.Payload = Builder.buildSlotRef(Slot, Source.Type, hir::PlaceCategory::ConstPlace, Range);
            }
            else
            {
                INK_RETURN_IF(!saveOperand(Source, SourceScope, Sequence, true).valid(), Err);
            }
            const auto IndexSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::LocalVar, .Type = Size, .Mutability = hir::Qualifier::Mut, .Span = Range, .DeclarationScope = SourceScope});
            const auto* Index = Builder.buildSlotRef(IndexSlot, Size, hir::PlaceCategory::MutablePlace, Range);
            if (Step.Spread)
            {
                const auto Element = SrcArrayInfo.ElementType;
                const auto Category = ConsumesArray ? hir::PlaceCategory::Rvalue : hir::PlaceCategory::ConstPlace;
                const auto* ElemAccess = Builder.buildArrayOrSliceIndex(Source.expression(), Index, Element, Category, hir::BoundsCheckMode::Unchecked, hir::PackedAccess::Aligned, Range);
                if (IsMapSpread)
                {
                    const auto& PairInfo = Table.get(Element);
                    CheckedExprResult KeyElem;
                    KeyElem.Type = PairInfo.TupleElements[0];
                    KeyElem.Category = Category;
                    KeyElem.Payload = Builder.buildTupleElement(ElemAccess, 0U, KeyElem.Type, Category, hir::PackedAccess::Aligned, Range);
                    KeyElem = finalizeUntypedOrConvert(std::move(KeyElem), Expected(0), Range);
                    INK_RETURN_IF(KeyElem.isError(), Err);

                    CheckedExprResult ValElem;
                    ValElem.Type = PairInfo.TupleElements[1];
                    ValElem.Category = Category;
                    ValElem.Payload = Builder.buildTupleElement(ElemAccess, 1U, ValElem.Type, Category, hir::PackedAccess::Aligned, Range);
                    ValElem = finalizeUntypedOrConvert(std::move(ValElem), Expected(1), Range);
                    INK_RETURN_IF(ValElem.isError(), Err);

                    Step.Values[0] = std::move(KeyElem);
                    Step.Values[1] = std::move(ValElem);
                }
                else
                {
                    Source.Payload = ElemAccess;
                    Source.Type = Element;
                    Source.Category = Category;
                    Source = finalizeUntypedOrConvert(std::move(Source), Expected(0), Range);
                    INK_RETURN_IF(Source.isError(), Err);
                }
            }
            if (Step.Count)
            {
                Sequence.push_back(Builder.buildSlotInit(IndexSlot, Number(0U), {}, Range));
                const auto* Insert = Push(Step);
                INK_RETURN_IF(!Insert, Err);
                const auto* Next = Builder.buildBinaryArith(hir::HirBinaryOpKind::Add, Index, Number(1U), Size, Range);
                const auto* Increment = Builder.buildAssign(hir::AssignmentMode::Undetermined, Index, Next, Size, {}, {}, Range);
                const std::array LoopStmts{Insert, Increment};
                const auto* Loop = Builder.buildBlock(Builder.pushCleanupScope(SourceScope, hir::CleanupScopeFlags::LoopBody), LoopStmts, Range);
                const auto* Test = Builder.buildBinaryArith(hir::HirBinaryOpKind::Lt, Index, Number(Step.Count), Table.builtinBool(), Range);
                Sequence.push_back(Builder.buildWhile(SourceScope, Test, {}, false, Loop, Active->NextTargetId++, Range));
            }
            Body.push_back(Builder.buildBlock(SourceScope, Sequence, Range));
        }
        CheckedExprResult Result;
        Result.Type = Target;
        Result.Payload = Builder.buildStmtExpr(Builder.buildBlock(BodyScope, Body, Span), Call(Selected.Finish, Receiver, {}, Span), Span);
        return Result;
    }
} // namespace ink::sema
