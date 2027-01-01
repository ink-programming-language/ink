#include "ink/sema/check/type_checker.h"
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/generics/pack_expander.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "iteration_methods.h"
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
                bool IterableSpread = false;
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
        const PackLengthMap KnownPacks = PackExpander::buildPackLengthMap(Session, Scope, &Active->ValuePacks);
        const auto Append = [&](const ast::Expr* Key, const ast::Expr* Value, bool Spread, std::uint64_t Count, core::SourceRange Range, std::uint32_t EllipsisOrd = 0U) -> bool
        {
            if (Spread && Key == nullptr && !KnownPacks.empty())
            {
                std::vector<core::Name> PackNames;
                std::size_t PackLen = 0U;
                PackExpander Expander(Session);
                std::vector<core::Name> Scanned;
                Expander.scanExprForPacks(Value, KnownPacks, Scanned);
                if (!Scanned.empty())
                {
                    INK_RETURN_IF(!Expander.collectParticipatingPacks(Value, KnownPacks, PackNames, PackLen, Active->Source, Range), false);
                    for (std::size_t E = 0U; E < PackLen; ++E)
                    {
                        const ScopedExpressionExpansion Expansion(*Active, {ExpansionPointKind::PackExpansion, expressionModule(), EllipsisOrd, static_cast<std::uint32_t>(E)});
                        const auto ElemScope = createPackElementScope(Scope, PackNames, E, Range);
                        auto& ElemStep = Steps.emplace_back();
                        ElemStep.Span = Range;
                        ElemStep.Count = 1U;
                        const auto Element = Expected(0);
                        auto Item = checkExpr(Value, ElemScope, Element, ExprUse::Argument);
                        Item = finalizeUntypedOrConvert(std::move(Item), Element, Value->getSourceRange());
                        INK_RETURN_IF(Item.isError() || !Item.expression(), false);
                        ElemStep.Values[0] = std::move(Item);
                        if (1U > Maximum - Capacity)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaCollectionCapacityOverflow>(Active->Source, Range);
                            return false;
                        }
                        Capacity += 1U;
                    }
                    return true;
                }
            }
            auto& Step = Steps.emplace_back();
            Step.Span = Range;
            Step.Spread = Spread;
            if (Spread)
            {
                auto& Source = Step.Values[0];
                Source = checkExpr(Value, Scope, std::nullopt);
                INK_RETURN_IF(Source.isError(), false);
                const auto& SrcInfo = Table.get(Source.Type);
                if (SrcInfo.Kind == hir::SemTypeKind::Array)
                {
                    if (!List)
                    {
                        // Map spread accepts a fixed array of 2-tuples `array[tuple[K, V], N]`.
                        const auto& ElemTy = Table.get(SrcInfo.ElementType);
                        if (ElemTy.Kind != hir::SemTypeKind::Tuple || ElemTy.TupleElements.size() != 2U)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaCollectionSpreadNoExpectedType>(Active->Source, Range);
                            return false;
                        }
                    }
                    Count = SrcInfo.ArrayCount;
                }
                else
                {
                    Step.IterableSpread = true;
                    Count = 0U;
                }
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
                INK_RETURN_IF(!Append(nullptr, Item.Value, Item.IsPackExpansion, 1U, Item.Span, Item.EllipsisTokenOrdinal), Err);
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
            if (Step.IterableSpread)
            {
                auto& Source = Step.Values.front();
                const auto Range = Step.Span;
                const auto SourceScope = Builder.pushCleanupScope(BodyScope);
                std::vector<const hir::HirStmt*> Sequence;
                const bool IsRvalueSrc = Source.Category == hir::PlaceCategory::Rvalue;
                const bool WantByValueIter = IsRvalueSrc && (List ? (Table.get(Params[0].Type).Kind != hir::SemTypeKind::Reference) : (Table.get(Params[0].Type).Kind != hir::SemTypeKind::Reference && Table.get(Params[1].Type).Kind != hir::SemTypeKind::Reference));
                const hir::PlaceCategory BaseCat = IsRvalueSrc ? hir::PlaceCategory::ConstPlace : Source.Category;
                const hir::TypeId SrcSlotTy = IsRvalueSrc ? Source.Type : Table.internReference(Source.Type, BaseCat == hir::PlaceCategory::MutablePlace ? hir::Qualifier::Mut : hir::Qualifier::Const);
                const hir::LocalSlotId SrcSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = SrcSlotTy, .Mutability = BaseCat == hir::PlaceCategory::MutablePlace ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = IsRvalueSrc ? hir::SlotBindingKind::Value : hir::SlotBindingKind::Reference, .Span = Range, .DeclarationScope = SourceScope});
                if (IsRvalueSrc)
                {
                    registerSlotDrop(SrcSlot, Source.Type, SourceScope, Range);
                    const auto* OwnedSrc = initializeOwnedValue(Source, Range);
                    INK_RETURN_IF(!OwnedSrc, Err);
                    Sequence.push_back(Builder.buildSlotInit(SrcSlot, OwnedSrc, statementTemporaries(OwnedSrc), Range));
                }
                else
                {
                    const auto* RefSrc = bindReference(Source, SrcSlotTy, ReferenceUse::Local, Range);
                    INK_RETURN_IF(!RefSrc, Err);
                    Sequence.push_back(Builder.buildSlotInit(SrcSlot, RefSrc, statementTemporaries(RefSrc), Range));
                }
                const hir::HirExpr* SrcSlotRef = Builder.buildSlotRef(SrcSlot, SrcSlotTy, IsRvalueSrc ? BaseCat : hir::PlaceCategory::ConstPlace, Range);
                const hir::HirExpr* SrcPlace = IsRvalueSrc ? SrcSlotRef : Builder.buildDeref(SrcSlotRef, Source.Type, BaseCat, Range);
                CheckedExprResult SrcObj{.Type = Source.Type, .Category = BaseCat, .Payload = SrcPlace};
                const auto ResolveIterMethod = [&](bool ByValue) -> std::optional<DirectCallPlan>
                {
                    const std::string_view MNameStr = ByValue ? protocolName(ProtocolMethod::Iter) : protocolName(ProtocolMethod::IterRef);
                    const core::Name MName = core::NamePool::instance().intern(MNameStr);
                    CandidateHosts Hosts;
                    auto Cands = lookupInstanceMethods(SrcObj, MName, Range, nullptr, nullptr, &Hosts);
                    auto ExtLayers = lookupExtendMethodLayers(Source.Type, BaseCat, MName, Range, false, nullptr, &Hosts);
                    std::vector<std::vector<hir::DefId>> Layers;
                    if (!Cands.empty())
                    {
                        Layers.push_back(std::move(Cands));
                    }
                    for (auto& L : ExtLayers)
                    {
                        Layers.push_back(std::move(L));
                    }
                    INK_RETURN_IF(Layers.empty(), std::nullopt);
                    const GenericCallContext GenCtx{.CallScope = Scope, .DefaultHostInstance = Table.get(Source.Type).InstanceKey, .HostInstances = &Hosts};
                    return Overloads.resolveLayeredCall(MNameStr, Layers, {}, {}, Active->IsComptimeOnly, Active->Source, Range, false, SrcPlace, {}, {}, &GenCtx);
                };
                bool UseByValueIter = WantByValueIter;
                auto IterPlan = ResolveIterMethod(UseByValueIter);
                if (!IterPlan && UseByValueIter)
                {
                    UseByValueIter = false;
                    IterPlan = ResolveIterMethod(false);
                }
                else if (!IterPlan && !UseByValueIter)
                {
                    UseByValueIter = true;
                    IterPlan = ResolveIterMethod(true);
                }
                if (!IterPlan)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaCollectionSpreadNoExpectedType>(Active->Source, Range);
                    return Err;
                }
                const CheckedExprResult IterCall = buildProtocolCall(*IterPlan, SrcObj, {}, {}, Range, false);
                INK_RETURN_IF(IterCall.isError() || !IterCall.expression(), Err);
                const hir::TypeId IterType = IterCall.Type;
                if (Table.requiresTargetLayout(IterType))
                {
                    INK_RETURN_IF(!Layouts.computeLayout(IterType, Active->Source, Range), Err);
                }
                const hir::LocalSlotId IterSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = IterType, .Mutability = hir::Qualifier::Mut, .Span = Range, .DeclarationScope = SourceScope});
                registerSlotDrop(IterSlot, IterType, SourceScope, Range);
                Sequence.push_back(Builder.buildSlotInit(IterSlot, IterCall.expression(), statementTemporaries(IterCall.expression()), Range));
                const hir::HirExpr* IterPlace = Builder.buildSlotRef(IterSlot, IterType, hir::PlaceCategory::MutablePlace, Range);
                CheckedExprResult IterObj{.Type = IterType, .Category = hir::PlaceCategory::MutablePlace, .Payload = IterPlace};
                const std::string_view NextName = protocolName(ProtocolMethod::Next);
                const core::Name NextMethodName = core::NamePool::instance().intern(NextName);
                CandidateHosts NextHosts;
                auto NextCands = lookupInstanceMethods(IterObj, NextMethodName, Range, nullptr, nullptr, &NextHosts);
                auto NextExtLayers = lookupExtendMethodLayers(IterType, hir::PlaceCategory::MutablePlace, NextMethodName, Range, false, nullptr, &NextHosts);
                std::vector<std::vector<hir::DefId>> NextLayers;
                if (!NextCands.empty())
                {
                    NextLayers.push_back(std::move(NextCands));
                }
                for (auto& L : NextExtLayers)
                {
                    NextLayers.push_back(std::move(L));
                }
                INK_RETURN_IF(NextLayers.empty(), errorExpr<core::DiagnosticKind::SemaCollectionSpreadNoExpectedType>(Range));
                const GenericCallContext NextGenCtx{.CallScope = Scope, .DefaultHostInstance = Table.get(IterType).InstanceKey, .HostInstances = &NextHosts};
                const auto NextPlan = Overloads.resolveLayeredCall(NextName, NextLayers, {}, {}, Active->IsComptimeOnly, Active->Source, Range, true, IterPlace, {}, {}, &NextGenCtx);
                INK_RETURN_IF(!NextPlan, Err);
                const hir::TypeId NextRetType = NextPlan->Detail->Signature.CanonicalSig.ReturnType;
                const auto LoopId = Active->NextTargetId++;
                const auto IterLoopScope = Builder.pushCleanupScope(SourceScope, hir::CleanupScopeFlags::LoopBody);
                std::vector<const hir::HirStmt*> IterLoopStmts;
                const CheckedExprResult NextCall = buildProtocolCall(*NextPlan, IterObj, {}, {}, Range, false);
                INK_RETURN_IF(NextCall.isError() || !NextCall.expression(), Err);
                const auto ResSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = NextRetType, .Mutability = hir::Qualifier::Mut, .Span = Range, .DeclarationScope = IterLoopScope});
                registerSlotDrop(ResSlot, NextRetType, IterLoopScope, Range);
                IterLoopStmts.push_back(Builder.buildSlotInit(ResSlot, NextCall.expression(), statementTemporaries(NextCall.expression()), Range));

                CheckedExprResult ElemVal;
                if (!UseByValueIter)
                {
                    const auto& PtrTy = Table.get(NextRetType);
                    INK_RETURN_IF(PtrTy.Kind != hir::SemTypeKind::Pointer, errorExpr<core::DiagnosticKind::SemaCollectionSpreadNoExpectedType>(Range));
                    const auto* PtrRef = Builder.buildSlotRef(ResSlot, NextRetType, hir::PlaceCategory::ConstPlace, Range);
                    const auto NullId = Session.constValPool().intern(ComptimeValue::makeNullPtr(NextRetType));
                    const auto* IsNull = Builder.buildBinaryArith(hir::HirBinaryOpKind::Eq, PtrRef, Builder.buildConstVal(NullId, NextRetType, hir::PlaceCategory::Rvalue, Range), Table.builtinBool(), Range);
                    const auto ExitScope = Builder.pushCleanupScope(IterLoopScope);
                    const std::array Break{Builder.buildJump(hir::JumpKind::Break, ExitScope, SourceScope, LoopId, Range)};
                    IterLoopStmts.push_back(Builder.buildIf(IsNull, {}, Builder.buildBlock(ExitScope, Break, Range), nullptr, Range));
                    ElemVal.Type = PtrTy.ElementType;
                    ElemVal.Category = hir::PlaceCategory::ConstPlace;
                    ElemVal.Payload = Builder.buildDeref(PtrRef, PtrTy.ElementType, hir::PlaceCategory::ConstPlace, Range);
                }
                else
                {
                    const auto Methods = findIterationMethods(Session, NextRetType, Active->Source, Range);
                    INK_RETURN_IF(!Methods.HasValue.valid() || !Methods.Take.valid(), errorExpr<core::DiagnosticKind::SemaCollectionSpreadNoExpectedType>(Range));
                    for (const auto OptMethod : {Methods.HasValue, Methods.Take})
                    {
                        if (OptMethod.InstanceKey != nullptr)
                        {
                            if (const auto* OptHdr = Session.findLoadedDeclHeader(OptMethod.MethodDef); OptHdr != nullptr && !OptHdr->IsSynthesized)
                            {
                                static_cast<void>(Types.resolveFuncSignature(OptMethod.MethodDef, OptMethod.InstanceKey));
                                enqueueIfInstantiated(OptMethod.MethodDef, OptMethod.InstanceKey, Range);
                            }
                        }
                    }
                    const hir::TypeId ElemTy = Table.get(NextRetType).InstanceKey->CanonicalArgs.front().typeArg();
                    const auto InvokeOpt = [&](hir::ResolvedMethodRef Method, hir::TypeId Return, hir::Qualifier Access)
                    {
                        const auto* Place = Builder.buildSlotRef(ResSlot, NextRetType, hir::PlaceCategory::MutablePlace, Range);
                        const auto* Recv = Builder.buildBindRef(Place, Access, Table.internReference(NextRetType, Access), Range);
                        hir::HirCallDesc OptCall;
                        OptCall.Target = hir::HirDirectCallTarget{Method.MethodDef, Method.InstanceKey, Recv};
                        OptCall.ResultType = Return;
                        OptCall.Span = Range;
                        return callResult(OptCall);
                    };
                    const auto HasValue = InvokeOpt(Methods.HasValue, Table.builtinBool(), hir::Qualifier::Const);
                    const auto* Empty = Builder.buildUnaryArith(hir::HirUnaryOpKind::LogicalNot, HasValue.expression(), Table.builtinBool(), Range);
                    const auto ExitScope = Builder.pushCleanupScope(IterLoopScope);
                    const std::array Break{Builder.buildJump(hir::JumpKind::Break, ExitScope, SourceScope, LoopId, Range)};
                    IterLoopStmts.push_back(Builder.buildIf(Empty, {}, Builder.buildBlock(ExitScope, Break, Range), nullptr, Range));
                    ElemVal = InvokeOpt(Methods.Take, ElemTy, hir::Qualifier::Mut);
                }
                LiteralStep ElemStep;
                ElemStep.Span = Range;
                if (!List)
                {
                    const auto& PairTy = Table.get(ElemVal.Type);
                    INK_RETURN_IF(PairTy.Kind != hir::SemTypeKind::Tuple || PairTy.TupleElements.size() != 2U, errorExpr<core::DiagnosticKind::SemaCollectionSpreadNoExpectedType>(Range));
                    const auto PairSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = ElemVal.Type, .Mutability = hir::Qualifier::Const, .Span = Range, .DeclarationScope = IterLoopScope});
                    if (ElemVal.Category == hir::PlaceCategory::Rvalue)
                    {
                        registerSlotDrop(PairSlot, ElemVal.Type, IterLoopScope, Range);
                        IterLoopStmts.push_back(Builder.buildSlotInit(PairSlot, ElemVal.expression(), statementTemporaries(ElemVal.expression()), Range));
                        ElemVal.Payload = Builder.buildSlotRef(PairSlot, ElemVal.Type, hir::PlaceCategory::ConstPlace, Range);
                        ElemVal.Category = hir::PlaceCategory::ConstPlace;
                    }
                    CheckedExprResult KeyPart{.Type = PairTy.TupleElements[0], .Category = ElemVal.Category, .Payload = Builder.buildTupleElement(ElemVal.expression(), 0U, PairTy.TupleElements[0], ElemVal.Category, hir::PackedAccess::Aligned, Range)};
                    KeyPart = finalizeUntypedOrConvert(std::move(KeyPart), Expected(0), Range);
                    INK_RETURN_IF(KeyPart.isError(), Err);
                    CheckedExprResult ValPart{.Type = PairTy.TupleElements[1], .Category = ElemVal.Category, .Payload = Builder.buildTupleElement(ElemVal.expression(), 1U, PairTy.TupleElements[1], ElemVal.Category, hir::PackedAccess::Aligned, Range)};
                    ValPart = finalizeUntypedOrConvert(std::move(ValPart), Expected(1), Range);
                    INK_RETURN_IF(ValPart.isError(), Err);
                    ElemStep.Values[0] = std::move(KeyPart);
                    ElemStep.Values[1] = std::move(ValPart);
                }
                else
                {
                    ElemVal = finalizeUntypedOrConvert(std::move(ElemVal), Expected(0), Range);
                    INK_RETURN_IF(ElemVal.isError(), Err);
                    ElemStep.Values[0] = std::move(ElemVal);
                }
                const auto* InsertStmt = Push(ElemStep);
                INK_RETURN_IF(!InsertStmt, Err);
                IterLoopStmts.push_back(InsertStmt);
                const auto TrueId = Session.constValPool().intern(ComptimeValue::makeBool(Table.builtinBool(), true));
                const auto* AlwaysTrue = Builder.buildConstVal(TrueId, Table.builtinBool(), hir::PlaceCategory::Rvalue, Range);
                Sequence.push_back(Builder.buildWhile(SourceScope, AlwaysTrue, {}, true, Builder.buildBlock(IterLoopScope, IterLoopStmts, Range), LoopId, Range));
                Body.push_back(Builder.buildBlock(SourceScope, Sequence, Range));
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
            bool ConsumesMapKey = false;
            bool ConsumesMapVal = false;
            if (Step.Spread && Source.Category == hir::PlaceCategory::Rvalue)
            {
                if (IsMapSpread)
                {
                    const auto& PairInfo = Table.get(SrcArrayInfo.ElementType);
                    ConsumesMapKey = Table.get(Params[0].Type).Kind != hir::SemTypeKind::Reference && PairInfo.TupleElements[0] == Expected(0) && hir::isMovableType(Table.get(PairInfo.TupleElements[0]));
                    ConsumesMapVal = Table.get(Params[1].Type).Kind != hir::SemTypeKind::Reference && PairInfo.TupleElements[1] == Expected(1) && hir::isMovableType(Table.get(PairInfo.TupleElements[1]));
                    ConsumesArray = ConsumesMapKey && ConsumesMapVal;
                }
                else
                {
                    ConsumesArray = Table.get(Params[0].Type).Kind != hir::SemTypeKind::Reference && SrcArrayInfo.ElementType == Expected(0) && hir::isMovableType(Table.get(SrcArrayInfo.ElementType));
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
                    const auto KeyCat = ConsumesArray ? hir::PlaceCategory::Rvalue : hir::PlaceCategory::ConstPlace;
                    const auto ValCat = ConsumesArray ? hir::PlaceCategory::Rvalue : hir::PlaceCategory::ConstPlace;
                    CheckedExprResult KeyElem;
                    KeyElem.Type = PairInfo.TupleElements[0];
                    KeyElem.Category = KeyCat;
                    KeyElem.Payload = Builder.buildTupleElement(ElemAccess, 0U, KeyElem.Type, KeyCat, hir::PackedAccess::Aligned, Range);
                    KeyElem = finalizeUntypedOrConvert(std::move(KeyElem), Expected(0), Range);
                    INK_RETURN_IF(KeyElem.isError(), Err);

                    CheckedExprResult ValElem;
                    ValElem.Type = PairInfo.TupleElements[1];
                    ValElem.Category = ValCat;
                    ValElem.Payload = Builder.buildTupleElement(ElemAccess, 1U, ValElem.Type, ValCat, hir::PackedAccess::Aligned, Range);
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
