#include "ink/sema/check/overload_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/generics/generic_deducer.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/arg_binder.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "candidate_batch.h"

#include <algorithm>
#include <expected>
#include <string>
#include <utility>
#include <variant>

namespace ink::sema
{
    namespace
    {
        int compareRankVectors(const std::vector<ConversionRank>& Left, const std::vector<ConversionRank>& Right) noexcept
        {
            const std::size_t Count = Left.size();
            bool LeftBetter = false;
            bool RightBetter = false;
            for (std::size_t I = 0; I < Count; ++I)
            {
                if (static_cast<std::uint8_t>(Left[I]) < static_cast<std::uint8_t>(Right[I]))
                {
                    LeftBetter = true;
                }
                else if (static_cast<std::uint8_t>(Right[I]) < static_cast<std::uint8_t>(Left[I]))
                {
                    RightBetter = true;
                }
            }
            INK_RETURN_IF(LeftBetter && !RightBetter, -1);
            INK_RETURN_IF(RightBetter && !LeftBetter, 1);
            return 0;
        }

        struct CandidateMatch
        {
                DirectCallPlan Plan;
                std::vector<ConversionRank> Ranks;
                std::size_t DefaultsUsed = 0;
                std::uint32_t ObserverOrdinal = 0;
                bool IsTemplate = false;
                bool HasWhereConstraint = false;
                CandidateDiagnostics* Diags = nullptr;
        };

        struct CandidateFailure
        {
                const SemDeclHeader* Header;
                core::SourceRange Span;
                std::variant<std::string, core::Diagnostic> Reason;
        };

        CandidateFailure bindingFailure(const DirectCallPlan& Plan, const ArgBindResult& Bound, std::span<const ParamBindSpec> Specs, std::span<const frontend::ast::Argument> Args, core::SourceId Source, core::SourceRange CallSpan)
        {
            const FormattedArgBindError Formatted = formatArgBindError(Bound, Specs, Args, CallSpan);
            INK_RETURN_IF(Bound.Error == ArgBindErrorKind::UnsupportedPackExpansion, {Plan.Header, Formatted.Span, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUnsupportedSyntax>(Formatted.Span, Formatted.Message).source(Source).build()});
            return {Plan.Header, Formatted.Span, Formatted.Message};
        }

        void diagnoseRejectedCandidates(SemaSession& Session, std::string_view CalleeName, core::SourceId Source, core::SourceRange CallSpan, std::span<CandidateFailure> Failures)
        {
            if (Failures.size() == 1U)
            {
                auto& Failure = Failures.front();
                if (auto* Specific = std::get_if<core::Diagnostic>(&Failure.Reason))
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(*Specific));
                }
                else
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoMatchingOverload>(Source, Failure.Span, CalleeName, std::get<std::string>(Failure.Reason));
                }
                return;
            }

            std::vector<core::DiagnosticRelatedInformation> Notes;
            for (const auto& Failure : Failures)
            {
                const auto* Specific = std::get_if<core::Diagnostic>(&Failure.Reason);
                const auto Description = Specific ? core::formatDiagnosticMessage(*Specific).Message : std::get<std::string>(Failure.Reason);
                Notes.push_back({core::DiagnosticRelatedKind::ConflictCandidate, Failure.Header->Origin.Source, Failure.Header->Origin.Span, {{core::DiagnosticArgumentName::FunctionName, std::string(CalleeName)}, {core::DiagnosticArgumentName::Description, Description}}});
            }
            Session.diagEmitter().emitError<core::DiagnosticKind::SemaNoMatchingOverload>(Source, CallSpan, Notes, CalleeName, "no viable candidate");
        }

        std::optional<std::string_view> invalidVariadicType(const SemaSession& Session, const CheckedExprResult& Arg)
        {
            INK_RETURN_IF(!Arg.Type.valid(), "unresolved overload");
            INK_RETURN_IF(Arg.isUntypedInt(), "comptime_int");
            INK_RETURN_IF(Arg.isNullPtr() || Arg.Type == Session.typeTable().builtinUntypedNullptr(), "nullptr");
            return std::nullopt;
        }

        std::expected<void, CandidateFailure> bindArguments(const SemaSession& Session, DirectCallPlan& Plan, std::span<const frontend::ast::Argument> Args, core::SourceId Source, core::SourceRange CallSpan)
        {
            const auto& Signature = Plan.Detail->Signature;
            const auto& Params = Signature.Params;
            const SemFunctionDetail* DefaultSource = Plan.Detail;
            if (Plan.Header && Plan.Header->Kind == SemDeclKind::Method && Plan.Header->OwnerDef.valid())
            {
                if (const auto OwnerType = Session.typeTable().findNominal(Plan.Header->OwnerDef, Plan.InstanceKey))
                {
                    if (const auto* Hier = Session.findNominalHierarchy(*OwnerType))
                    {
                        for (std::size_t S = 0U; S < Hier->MethodSlots.size() && S < Hier->VirtualIntroDecls.size(); ++S)
                        {
                            if (Hier->MethodSlots[S].MethodDef == Plan.Header->Def && Hier->VirtualIntroDecls[S].MethodDef != Plan.Header->Def)
                            {
                                const auto& Ref = Hier->VirtualIntroDecls[S];
                                if (const auto* Intro = Session.findFunctionDetail(Ref.MethodDef, Ref.InstanceKey))
                                {
                                    DefaultSource = Intro;
                                    Plan.DefaultSource = Ref;
                                }
                                break;
                            }
                        }
                    }
                }
            }
            std::vector<ParamBindSpec> Specs;
            Specs.reserve(Params.size());
            for (std::size_t P = 0U; P < Params.size(); ++P)
            {
                const bool HasDefault = Params[P].DefaultAst != nullptr || (DefaultSource != Plan.Detail && P < DefaultSource->Signature.Params.size() && DefaultSource->Signature.Params[P].DefaultAst != nullptr);
                Specs.push_back(ParamBindSpec{.Name = Params[P].Name, .IsAnonymous = Params[P].IsAnonymous, .HasDefault = HasDefault});
            }
            auto Bound = bindArgumentsToParams(Specs, Args, Signature.CanonicalSig.IsCVariadic);
            INK_RETURN_UNEXPECTED_IF(!Bound.ok(), bindingFailure(Plan, Bound, Specs, Args, Source, CallSpan));
            Plan.ParamToEvalOrderMap = std::move(Bound.ParamToArgIndex);
            Plan.VariadicEvalIndices = std::move(Bound.VariadicArgIndices);
            Plan.Arguments.resize(Args.size());
            for (std::size_t P = 0U; P < Params.size(); ++P)
            {
                if (Plan.ParamToEvalOrderMap[P] != DirectCallPlan::UseDefault)
                {
                    Plan.Arguments[Plan.ParamToEvalOrderMap[P]].ParameterType = Params[P].Type;
                }
            }
            for (const std::uint32_t VarIdx : Plan.VariadicEvalIndices)
            {
                Plan.Arguments[VarIdx].Conversion.Rank = ConversionRank::CVariadic;
            }
            return {};
        }

        std::optional<std::size_t> chooseBestCandidate(std::span<const CandidateMatch> Viable)
        {
            // Pairwise dominance filter.
            std::vector<bool> Dominated(Viable.size(), false);
            for (std::size_t I = 0; I < Viable.size(); ++I)
            {
                for (std::size_t J = 0; J < Viable.size(); ++J)
                {
                    if (I == J)
                    {
                        continue;
                    }
                    const int Cmp = compareRankVectors(Viable[I].Ranks, Viable[J].Ranks);
                    if (Cmp < 0)
                    {
                        Dominated[J] = true;
                    }
                }
            }

            std::vector<std::size_t> Winners;
            for (std::size_t I = 0; I < Viable.size(); ++I)
            {
                if (!Dominated[I])
                {
                    Winners.push_back(I);
                }
            }

            if (Winners.size() > 1U && std::all_of(Winners.begin() + 1, Winners.end(), [&](std::size_t Index)
                                                   {
                                                       return Viable[Index].Ranks == Viable[Winners.front()].Ranks;
                                                   }))
            {
                const auto Best = std::min_element(Winners.begin(), Winners.end(), [&](std::size_t Left, std::size_t Right)
                                                   {
                                                       return Viable[Left].DefaultsUsed < Viable[Right].DefaultsUsed;
                                                   });
                const std::size_t MinimumDefaults = Viable[*Best].DefaultsUsed;
                std::erase_if(Winners, [&](std::size_t Index)
                              {
                                  return Viable[Index].DefaultsUsed != MinimumDefaults;
                              });
                // Tie-breaker (call-overload-tiebreak): non-template beats template; constrained template beats unconstrained template.
                if (Winners.size() > 1U)
                {
                    const bool AnyNonTemplate = std::ranges::any_of(Winners, [&](std::size_t Idx)
                                                                    {
                                                                        return !Viable[Idx].IsTemplate;
                                                                    });
                    if (AnyNonTemplate)
                    {
                        std::erase_if(Winners, [&](std::size_t Idx)
                                      {
                                          return Viable[Idx].IsTemplate;
                                      });
                    }
                    else
                    {
                        const bool AnyConstrained = std::ranges::any_of(Winners, [&](std::size_t Idx)
                                                                        {
                                                                            return Viable[Idx].HasWhereConstraint;
                                                                        });
                        if (AnyConstrained)
                        {
                            std::erase_if(Winners, [&](std::size_t Idx)
                                          {
                                              return !Viable[Idx].HasWhereConstraint;
                                          });
                        }
                    }
                }
            }

            INK_RETURN_IF(Winners.size() != 1U, std::nullopt);
            return Winners.front();
        }

        void computeObservedBindings(const SemSignatureDetail& Signature, std::span<const frontend::ast::Argument> RawArgs, std::size_t SourceOffset, std::vector<CallArgumentBinding>& OutBindings, std::optional<std::uint32_t>& OutNextParameter)
        {
            OutBindings.clear();
            OutNextParameter = std::nullopt;
            const auto& Params = Signature.Params;
            std::vector<bool> Bound(Params.size(), false);
            std::size_t NextPos = 0U;
            bool SawLabeled = false;
            for (std::size_t I = 0U; I < RawArgs.size(); ++I)
            {
                const auto& Arg = RawArgs[I];
                if (Arg.Label && Arg.Label->isIdentifier())
                {
                    SawLabeled = true;
                    const core::Name LabelName = Arg.Label->identifier();
                    for (std::size_t P = 0U; P < Params.size(); ++P)
                    {
                        if (!Params[P].IsAnonymous && Params[P].Name == LabelName && !Bound[P])
                        {
                            Bound[P] = true;
                            OutBindings.push_back(CallArgumentBinding{static_cast<std::uint32_t>(I + SourceOffset), static_cast<std::uint32_t>(P)});
                            break;
                        }
                    }
                }
                else if (!SawLabeled)
                {
                    while (NextPos < Params.size() && Bound[NextPos])
                    {
                        ++NextPos;
                    }
                    if (NextPos < Params.size())
                    {
                        Bound[NextPos] = true;
                        OutBindings.push_back(CallArgumentBinding{static_cast<std::uint32_t>(I + SourceOffset), static_cast<std::uint32_t>(NextPos)});
                        ++NextPos;
                    }
                    else if (Signature.CanonicalSig.IsCVariadic)
                    {
                        OutBindings.push_back(CallArgumentBinding{static_cast<std::uint32_t>(I + SourceOffset), static_cast<std::uint32_t>(Params.size())});
                    }
                }
            }
            for (std::size_t P = 0U; P < Params.size(); ++P)
            {
                if (!Bound[P])
                {
                    OutNextParameter = static_cast<std::uint32_t>(P);
                    return;
                }
            }
            if (Signature.CanonicalSig.IsCVariadic)
            {
                OutNextParameter = static_cast<std::uint32_t>(Params.size());
            }
        }
        ConversionRank matchConcreteArgumentReadOnly(const SemaSession& Session, const CheckedExprResult& Value, hir::TypeId ParameterType) noexcept
        {
            if (Value.IsDivergent)
            {
                return ConversionRank::Exact;
            }
            if (!ParameterType.valid() || !Value.Type.valid())
            {
                return ConversionRank::Inviable;
            }
            const auto& Types = Session.typeTable();
            if (!Types.contains(ParameterType) || !Types.contains(Value.Type))
            {
                return ConversionRank::Inviable;
            }
            if (ParameterType == hir::TypeTable::builtinError() || Value.Type == hir::TypeTable::builtinError())
            {
                return ConversionRank::Exact;
            }
            const auto& DstInfo = Types.get(ParameterType);
            const auto& SrcInfo = Types.get(Value.Type);
            if (DstInfo.Kind == hir::SemTypeKind::Reference)
            {
                const hir::TypeId Target = DstInfo.ElementType;
                if (!DstInfo.IsConstQual)
                {
                    if (Value.Category != hir::PlaceCategory::MutablePlace)
                    {
                        return ConversionRank::Inviable;
                    }
                    if (Value.Type == Target)
                    {
                        return ConversionRank::Exact;
                    }
                    return ConversionChecker::polymorphicUpcastKind(Session, Value.Type, Target) ? ConversionRank::CallableOrPolymorphic : ConversionRank::Inviable;
                }
                if (Value.Type == Target)
                {
                    return Value.Category == hir::PlaceCategory::MutablePlace ? ConversionRank::MutableToValue : ConversionRank::Exact;
                }
                if (ConversionChecker::polymorphicUpcastKind(Session, Value.Type, Target))
                {
                    return Value.Category == hir::PlaceCategory::MutablePlace ? ConversionRank::PolymorphicAddConst : ConversionRank::CallableOrPolymorphic;
                }
                return ConversionRank::Inviable;
            }
            if (Value.Type == ParameterType)
            {
                return Value.Category == hir::PlaceCategory::MutablePlace ? ConversionRank::MutableToValue : ConversionRank::Exact;
            }
            if (SrcInfo.Kind == hir::SemTypeKind::Pointer && DstInfo.Kind == hir::SemTypeKind::Pointer && (!SrcInfo.IsConstQual || DstInfo.IsConstQual))
            {
                if (SrcInfo.ElementType == DstInfo.ElementType && !SrcInfo.IsConstQual && DstInfo.IsConstQual)
                {
                    return ConversionRank::AddConst;
                }
                if (ConversionChecker::polymorphicUpcastKind(Session, SrcInfo.ElementType, DstInfo.ElementType))
                {
                    return (!SrcInfo.IsConstQual && DstInfo.IsConstQual) ? ConversionRank::PolymorphicAddConst : ConversionRank::CallableOrPolymorphic;
                }
            }
            if (hir::hasTypeFlag(SrcInfo.Flags, hir::TypeFlags::IsClass) && hir::hasTypeFlag(DstInfo.Flags, hir::TypeFlags::IsClass) && ConversionChecker::isDerivedClassOf(Session, Value.Type, ParameterType))
            {
                return ConversionRank::CallableOrPolymorphic;
            }
            if (DstInfo.Kind == hir::SemTypeKind::Slice && SrcInfo.ElementType == DstInfo.ElementType)
            {
                if (SrcInfo.Kind == hir::SemTypeKind::Slice && !SrcInfo.IsConstQual && DstInfo.IsConstQual)
                {
                    return ConversionRank::AddConst;
                }
                if (SrcInfo.Kind == hir::SemTypeKind::Array && (DstInfo.IsConstQual || Value.Category == hir::PlaceCategory::MutablePlace))
                {
                    return (DstInfo.IsConstQual && Value.Category == hir::PlaceCategory::MutablePlace) ? ConversionRank::PolymorphicAddConst : ConversionRank::CallableOrPolymorphic;
                }
            }
            return ConversionRank::Inviable;
        }
    } // namespace

    OverloadResolver::OverloadResolver(SemaSession& Session, FfiValidator& Ffi)
        : Session(Session),
          Ffi(Ffi)
    {
    }

    void OverloadResolver::observeSignatureCandidates(const SemaSession& Session, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, CallBindingObserver& Observer)
    {
        std::vector<CandidateMatch> Viable;
        std::uint32_t NextObserverOrdinal = 0U;
        for (const hir::DefId CandDef : Candidates)
        {
            const SemDeclHeader* Header = Session.findLoadedDeclHeader(CandDef);
            if (Header == nullptr || Header->IsTemplate)
            {
                continue;
            }
            const SemFunctionDetail* Detail = Session.findFunctionDetail(CandDef);
            if (Detail == nullptr)
            {
                continue;
            }
            const std::uint32_t CandOrdinal = NextObserverOrdinal++;
            std::vector<CallArgumentBinding> ObservedBindings;
            std::optional<std::uint32_t> NextParam;
            computeObservedBindings(Detail->Signature, RawArgs, 0U, ObservedBindings, NextParam);
            Observer.onCandidate(CandOrdinal, CandDef, Detail->Signature, ObservedBindings, NextParam);

            CandidateMatch Match;
            Match.ObserverOrdinal = CandOrdinal;
            Match.Plan.Header = Header;
            Match.Plan.Detail = Detail;
            if (!bindArguments(Session, Match.Plan, RawArgs, {}, {}))
            {
                continue;
            }
            Match.DefaultsUsed = static_cast<std::size_t>(std::count(Match.Plan.ParamToEvalOrderMap.begin(), Match.Plan.ParamToEvalOrderMap.end(), DirectCallPlan::UseDefault));
            bool AllViable = true;
            for (std::size_t I = 0U; I < Match.Plan.Arguments.size(); ++I)
            {
                const auto& Arg = Match.Plan.Arguments[I];
                if (Arg.Conversion.Rank == ConversionRank::CVariadic)
                {
                    if (I >= ProbedArgs.size() || invalidVariadicType(Session, ProbedArgs[I]).has_value())
                    {
                        AllViable = false;
                        break;
                    }
                    Match.Ranks.push_back(ConversionRank::CVariadic);
                }
                else
                {
                    if (I >= ProbedArgs.size())
                    {
                        AllViable = false;
                        break;
                    }
                    const ConversionRank Rank = matchConcreteArgumentReadOnly(Session, ProbedArgs[I], Arg.ParameterType);
                    if (Rank == ConversionRank::Inviable)
                    {
                        AllViable = false;
                        break;
                    }
                    Match.Ranks.push_back(Rank);
                }
            }
            if (AllViable && Match.Ranks.size() == RawArgs.size())
            {
                Viable.push_back(std::move(Match));
            }
        }
        if (!Viable.empty())
        {
            if (const auto Best = chooseBestCandidate(Viable))
            {
                Observer.onSelection(Viable[*Best].ObserverOrdinal);
            }
        }
    }

    std::expected<ConversionPlan, core::Diagnostic> OverloadResolver::matchVariadicArgument(const CheckedExprResult& Value, hir::AbiKind Abi, core::SourceId Source, core::SourceRange Span) const
    {
        const auto Invalid = invalidVariadicType(Session, Value);
        INK_RETURN_UNEXPECTED_IF(Invalid, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaInvalidCVariadicArg>(Span, *Invalid).source(Source).build());

        ConversionPlan Plan{ConversionRank::CVariadic, IdentityConversion{}};
        const auto* Branch = Value.conditional();
        INK_RETURN_UNEXPECTED_IF(Branch && Branch->ConflictingDefault.valid(), core::makeDiagnosticBuilder<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Span, formatTypeName(Session, Branch->ConflictingDefault), formatTypeName(Session, Value.Type), "conditional expression").source(Source).build());
        if (Branch || Value.shift())
        {
            auto DefaultPlan = ConversionChecker(Session).checkImplicitConversion(Value, Value.Type, Source, Span, false);
            INK_RETURN_UNEXPECTED_IF(DefaultPlan.Rank == ConversionRank::Inviable, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow>(Span).source(Source).build());
            Plan.Action = std::move(DefaultPlan.Action);
        }

        if (!Value.isUntypedFloat() && !Value.IsDivergent && Abi != hir::AbiKind::Ink)
        {
            const auto Safety = Ffi.queryPositionSafety(Value.Type, Abi, false, Source, Span);
            INK_RETURN_UNEXPECTED_IF(!Safety, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaInvalidCVariadicArg>(Span, formatTypeName(Session, Value.Type)).source(Source).build());
            INK_RETURN_UNEXPECTED_IF(!Safety->Safe, Ffi.buildUnsafeDiagnostic(*Safety, Value.Type, Abi, Source, Span));
        }
        return Plan;
    }

    bool OverloadResolver::promoteVariadicArg(const CheckedExprResult& Arg, hir::AbiKind Abi, const hir::HirExpr*& OutExpr, hir::HirBuilder& Builder, core::SourceId Source, core::SourceRange Span) const
    {
        hir::TypeId EffectiveType = Arg.Type;
        const hir::HirExpr* Expr = Arg.expression();
        constexpr auto F64 = hir::TypeTable::builtin(hir::BuiltinType::F64);
        if (Arg.isUntypedFloat())
        {
            UntypedNumericEvaluator NumEval(Session);
            const auto Narrowed = NumEval.narrowUntypedToConcrete(*Arg.untyped(), F64, Source, Span, true);
            INK_RETURN_IF(!Narrowed.has_value(), false);
            EffectiveType = F64;
            Expr = Builder.buildConstVal(*Narrowed, F64, hir::PlaceCategory::Rvalue, Span);
            INK_RETURN_IF(!Ffi.checkFfiSafety(EffectiveType, Abi, false, Source, Span), false);
        }

        const hir::SemType& Info = Session.typeTable().get(EffectiveType);
        const std::uint32_t CIntBits = Session.target().cIntBitWidth();
        const hir::TypeId CIntType = Session.typeTable().builtinInt(static_cast<std::uint16_t>(CIntBits), hir::Signedness::Signed);

        if (Info.Kind == hir::SemTypeKind::Float32)
        {
            Expr = Builder.buildCast(hir::HirCastKind::FloatExtendOrTrunc, Expr, F64, Span);
        }
        else if (Info.Kind == hir::SemTypeKind::Bool)
        {
            Expr = Builder.buildCast(hir::HirCastKind::BoolToInt, Expr, CIntType, Span);
        }
        else if ((Info.Kind == hir::SemTypeKind::Int || Info.Kind == hir::SemTypeKind::UInt) && Info.BitWidth < CIntBits)
        {
            Expr = Builder.buildCast(hir::HirCastKind::IntExtendOrTrunc, Expr, CIntType, Span);
        }

        OutExpr = Expr;
        return true;
    }

    ConversionPlan OverloadResolver::matchArgument(const CheckedExprResult& Value, hir::TypeId ParameterType, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const
    {
        const auto& Type = Session.typeTable().get(ParameterType);
        const bool IsRef = Type.Kind == hir::SemTypeKind::Reference;
        const ConversionChecker Checker(Session);
        if (IsRef && Value.expression() && Value.expression()->isUnalignedPacked())
        {
            if (EmitDiag)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaPackedUnalignedAccessForbidden>(Source, Span, formatTypeName(Session, Value.Type), "reference binding requires natural alignment");
            }
            return {};
        }
        if (IsRef)
        {
            return Checker.checkRefBinding(Value, ParameterType, Source, Span, EmitDiag);
        }
        return Checker.checkImplicitConversion(Value, ParameterType, Source, Span, EmitDiag);
    }

    std::optional<DirectCallPlan> OverloadResolver::bindContextualCandidate(hir::ResolvedMethodRef Method, std::span<const frontend::ast::Argument> Args, std::span<const CheckedExprResult> Probed, const GenericCallContext* Context, bool InComptime, core::SourceId Source, core::SourceRange Span) const
    {
        const auto* Header = Session.findLoadedDeclHeader(Method.MethodDef);
        INK_RETURN_IF(!Header || Header->IsTemplate || (Header->IsComptime && !InComptime) || (Context && Context->HasExplicitGenericArgs), std::nullopt);
        const auto* Detail = Session.readFunctionSignature(Method.MethodDef, Source, Span, Method.InstanceKey);
        INK_RETURN_IF(!Detail, std::nullopt);
        const bool Qualified = Context && Context->QualifiedReceiverType.valid() && !Header->IsStatic;
        if (Qualified)
        {
            INK_RETURN_IF(Args.empty() || Args.front().Label || !Probed.front().expression() || matchArgument(Probed.front(), Detail->Signature.CanonicalSig.ReceiverType, Source, Args.front().Span, false).Rank == ConversionRank::Inviable, std::nullopt);
            Args = Args.subspan(1U);
        }
        DirectCallPlan Plan{.Header = Header, .Detail = Detail, .InstanceKey = Method.InstanceKey, .ConsumesFirstArgument = Qualified};
        INK_RETURN_IF(!bindArguments(Session, Plan, Args, Source, Span), std::nullopt);
        return Plan;
    }

    std::vector<hir::ResolvedMethodRef> CandidateHosts::bind(std::span<const hir::DefId> Layer, const CandidateHosts* Hosts, const hir::MonomorphKey* Fallback)
    {
        std::vector<hir::ResolvedMethodRef> Result;
        Result.reserve(Layer.size());
        for (const auto Def : Layer)
        {
            if (Hosts)
            {
                if (const auto It = Hosts->Instances.find(Def); It != Hosts->Instances.end())
                {
                    for (const auto* Key : It->second)
                    {
                        Result.push_back({Def, Key});
                    }
                    continue;
                }
            }
            Result.push_back({Def, Fallback});
        }
        return Result;
    }

    std::optional<DirectCallPlan> OverloadResolver::resolveDirectCall(std::string_view CalleeName, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan, bool DiagnoseUnavailable, const hir::HirExpr* Receiver, const ArgumentProbe& Probe, const std::function<void()>& NoViable, const GenericCallContext* GenericCtx, CallBindingObserver* Observer)
    {
        return resolveLayeredCall(CalleeName, {}, RawArgs, ProbedArgs, InComptimeContext, Source, CallSpan, DiagnoseUnavailable, Receiver, Probe, NoViable, GenericCtx, Candidates, Observer);
    }

    std::optional<DirectCallPlan> OverloadResolver::resolveLayeredCall(std::string_view CalleeName, std::span<const std::vector<hir::DefId>> CandidateLayers, std::span<const frontend::ast::Argument> AllArgs, std::span<const CheckedExprResult> AllProbed, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan, bool DiagnoseUnavailable, const hir::HirExpr* Receiver, const ArgumentProbe& Probe, const std::function<void()>& NoViable, const GenericCallContext* GenericCtx, std::span<const hir::DefId> PrimaryLayer, CallBindingObserver* Observer)
    {
        const bool HasExplicitGen = GenericCtx != nullptr && GenericCtx->HasExplicitGenericArgs;
        std::vector<CandidateFailure> AllFailures;
        std::uint32_t NextObserverOrdinal = 0U;
        for (std::size_t Index = 0; Index <= CandidateLayers.size(); ++Index)
        {
            const std::span<const hir::DefId> Layer = Index == 0 ? PrimaryLayer : std::span<const hir::DefId>(CandidateLayers[Index - 1]);
            if (Layer.empty())
            {
                continue;
            }
            const auto BoundLayer = CandidateHosts::bind(Layer, GenericCtx ? GenericCtx->HostInstances : nullptr, GenericCtx ? GenericCtx->DefaultHostInstance : nullptr);
            const std::uint32_t LayerStartOrdinal = NextObserverOrdinal;
            for (;;)
            {
                NextObserverOrdinal = LayerStartOrdinal;
                CandidateBatch Batch{Session.queryEngine(), {}};
                std::vector<CandidateMatch> Viable;
                std::vector<CandidateFailure> LayerFailures;
                std::unordered_map<std::size_t, CheckedExprResult> CheckedLambdaCache;
                std::unordered_set<std::size_t> ConflictingLambdaArgs;
                std::vector<std::optional<DeductionResult>> PreDeduced(BoundLayer.size());
                std::vector<bool> PreHardError(BoundLayer.size(), false);
                std::vector<bool> PreWait(BoundLayer.size(), false);

                // Cross-candidate contextual lambda consensus barrier:
                // When deferred contextual lambdas are present alongside template candidates, gather expected
                // lambda signatures across ALL surviving candidates in this layer before checking any lambda body once.
                bool HasDeferredLambdaInLayer = false;
                if (GenericCtx != nullptr && GenericCtx->CheckLambda)
                {
                    for (std::size_t A = 0U; A < AllArgs.size() && A < AllProbed.size(); ++A)
                    {
                        if (!AllProbed[A].Type.valid() && AllArgs[A].Value != nullptr && frontend::ast::isa<frontend::ast::LambdaExpr>(AllArgs[A].Value))
                        {
                            HasDeferredLambdaInLayer = true;
                            break;
                        }
                    }
                }
                if (HasDeferredLambdaInLayer && Instantiator != nullptr)
                {
                    std::unordered_map<std::size_t, std::vector<hir::TypeId>> ExpectedTypesByArg;
                    for (std::size_t CandIdx = 0U; CandIdx < BoundLayer.size(); ++CandIdx)
                    {
                        const auto [PreCandDef, PreHostInst] = BoundLayer[CandIdx];
                        const SemDeclHeader* PreHdr = Session.findLoadedDeclHeader(PreCandDef);
                        if (PreHdr == nullptr || (HasExplicitGen && !PreHdr->IsTemplate))
                        {
                            continue;
                        }
                        const bool PreQual = GenericCtx && GenericCtx->QualifiedReceiverType.valid() && !PreHdr->IsStatic;
                        if (PreQual && (AllArgs.empty() || AllArgs.front().Label || AllProbed.empty() || !AllProbed.front().expression()))
                        {
                            continue;
                        }
                        const std::size_t PreOff = PreQual ? 1U : 0U;
                        if (PreHdr->IsTemplate)
                        {
                            const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(PreCandDef));
                            if (!LoadedSkel || *LoadedSkel == nullptr)
                            {
                                continue;
                            }
                            const auto PreRaw = AllArgs.subspan(PreOff);
                            const auto PreProbed = AllProbed.subspan(PreOff);
                            std::vector<CallArgCandidateView> PreViews;
                            PreViews.reserve(PreRaw.size());
                            for (std::size_t A = 0U; A < PreRaw.size(); ++A)
                            {
                                CallArgCandidateView V;
                                if (PreRaw[A].Label && PreRaw[A].Label->isIdentifier())
                                {
                                    V.Label = PreRaw[A].Label->identifier();
                                }
                                V.RawExpr = PreRaw[A].Value;
                                V.Span = PreRaw[A].Span;
                                if (A < PreProbed.size())
                                {
                                    V.Type = PreProbed[A].Type;
                                    V.Category = PreProbed[A].Category;
                                    V.IsUntypedInt = PreProbed[A].isUntypedInt();
                                    V.IsUntypedFloat = PreProbed[A].isUntypedFloat();
                                    V.IsNullPtr = PreProbed[A].isNullPtr();
                                    if (!PreProbed[A].Type.valid() && PreRaw[A].Value != nullptr && frontend::ast::isa<frontend::ast::LambdaExpr>(PreRaw[A].Value))
                                    {
                                        V.IsDeferredContextualLambda = true;
                                        V.LambdaIndex = static_cast<std::uint32_t>(A);
                                    }
                                }
                                PreViews.push_back(V);
                            }
                            CandidateDiagnostics& PreDiags = Batch.Pending.emplace_back();
                            CandidateEffectScope PreEffect(Session.diagEmitter(), PreDiags);
                            SfinaeDiagTrap PreTrap(Session.diagEmitter());
                            auto PreDed = Instantiator->deducer().deduceForCall(**LoadedSkel, HasExplicitGen, HasExplicitGen ? GenericCtx->ExplicitGenericArgs : std::span<const frontend::ast::GenericArg>{}, PreViews, GenericCtx->CallScope, true, true, Source, CallSpan, PreHostInst);
                            PreHardError[CandIdx] = PreTrap.encounteredHardError() || PreDed.Failure == DeductionFailureKind::HardError;
                            PreWait[CandIdx] = Session.queryEngine().hasPendingExpansionWait();
                            if (PreDed.Continuation && !PreHardError[CandIdx] && !PreWait[CandIdx])
                            {
                                for (const auto& LamPos : PreDed.Continuation->Arguments)
                                {
                                    if (LamPos.ExpectedType.has_value())
                                    {
                                        ExpectedTypesByArg[LamPos.ExpandedArgument + PreOff].push_back(*LamPos.ExpectedType);
                                    }
                                }
                            }
                            PreDeduced[CandIdx] = std::move(PreDed);
                        }
                        else if (const auto PrePlan = bindContextualCandidate({PreCandDef, PreHostInst}, AllArgs, AllProbed, GenericCtx, InComptimeContext, Source, CallSpan))
                        {
                            for (std::size_t A = 0U; A < PrePlan->Arguments.size(); ++A)
                            {
                                const std::size_t SrcIdx = A + PreOff;
                                if (SrcIdx < AllProbed.size() && !AllProbed[SrcIdx].Type.valid() && PrePlan->Arguments[A].ParameterType.valid())
                                {
                                    const auto& PT = Session.typeTable().get(PrePlan->Arguments[A].ParameterType);
                                    if (PT.Kind == hir::SemTypeKind::Function)
                                    {
                                        ExpectedTypesByArg[SrcIdx].push_back(PrePlan->Arguments[A].ParameterType);
                                    }
                                }
                            }
                        }
                    }
                    for (const auto& [SrcIdx, ExpTypes] : ExpectedTypesByArg)
                    {
                        if (ExpTypes.empty())
                        {
                            continue;
                        }
                        const auto& FirstInfo = Session.typeTable().get(ExpTypes.front());
                        if (FirstInfo.Kind != hir::SemTypeKind::Function || FirstInfo.FuncSig == nullptr)
                        {
                            continue;
                        }
                        hir::SemFuncSig Consensus = *FirstInfo.FuncSig;
                        bool ParamsAgree = true;
                        for (std::size_t E = 1U; E < ExpTypes.size(); ++E)
                        {
                            const auto& OtherInfo = Session.typeTable().get(ExpTypes[E]);
                            if (OtherInfo.Kind != hir::SemTypeKind::Function || OtherInfo.FuncSig == nullptr || OtherInfo.FuncSig->Params.size() != Consensus.Params.size())
                            {
                                ParamsAgree = false;
                                break;
                            }
                            for (std::size_t P = 0U; P < Consensus.Params.size(); ++P)
                            {
                                if (OtherInfo.FuncSig->Params[P].Type != Consensus.Params[P].Type)
                                {
                                    ParamsAgree = false;
                                    break;
                                }
                            }
                            if (!ParamsAgree)
                            {
                                break;
                            }
                            if (OtherInfo.FuncSig->ReturnType != Consensus.ReturnType)
                            {
                                Consensus.ReturnType = Session.typeTable().builtinError();
                            }
                        }
                        if (!ParamsAgree)
                        {
                            ConflictingLambdaArgs.insert(SrcIdx);
                            continue;
                        }
                        const hir::TypeId ConsensusTy = Session.typeTable().internFunc(Consensus);
                        auto Checked = GenericCtx->CheckLambda(SrcIdx, ConsensusTy);
                        if (Checked && !Checked->isError())
                        {
                            CheckedLambdaCache.emplace(SrcIdx, std::move(*Checked));
                        }
                    }
                }

                for (std::size_t CandIdx = 0U; CandIdx < BoundLayer.size(); ++CandIdx)
                {
                    const auto [CandDef, HostInst] = BoundLayer[CandIdx];
                    CandidateMatch Match;
                    INK_RETURN_IF(Session.options().Cancel.isCancelled(), std::nullopt);
                    const SemDeclHeader* Header = Session.findLoadedDeclHeader(CandDef);
                    if (Header == nullptr)
                    {
                        continue;
                    }
                    // Per gen-deduction: explicit GenericArgs (including []) filter to template candidates only.
                    if (HasExplicitGen && !Header->IsTemplate)
                    {
                        continue;
                    }
                    const bool QualifiedInstance = GenericCtx && GenericCtx->QualifiedReceiverType.valid() && !Header->IsStatic;
                    if (QualifiedInstance && (AllArgs.empty() || AllArgs.front().Label || AllProbed.empty() || !AllProbed.front().expression() || (AllProbed.front().Type != GenericCtx->QualifiedReceiverType && !ConversionChecker::polymorphicUpcastKind(Session, AllProbed.front().Type, GenericCtx->QualifiedReceiverType))))
                    {
                        LayerFailures.push_back({Header, CallSpan, "expected a positional receiver of the qualified type"});
                        continue;
                    }
                    const std::size_t Offset = QualifiedInstance ? 1U : 0U;
                    const auto RawArgs = AllArgs.subspan(Offset);
                    const auto ProbedArgs = AllProbed.subspan(Offset);
                    Match.Diags = &Batch.Pending.emplace_back();
                    CandidateEffectScope EffectScope(Session.diagEmitter(), *Match.Diags);
                    SfinaeDiagTrap Trap(Session.diagEmitter());

                    const SemFunctionDetail* Detail = nullptr;
                    const hir::MonomorphKey* SelectedInstanceKey = HostInst;
                    std::vector<CheckedExprResult> LocalProbed(ProbedArgs.begin(), ProbedArgs.end());

                    if (Header->IsTemplate)
                    {
                        if (Instantiator == nullptr)
                        {
                            continue;
                        }
                        const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(CandDef));
                        if (!LoadedSkel || *LoadedSkel == nullptr)
                        {
                            continue;
                        }
                        const TemplateSkeleton& Skel = **LoadedSkel;
                        Match.IsTemplate = true;
                        Match.HasWhereConstraint = Skel.WhereAst != nullptr;

                        std::vector<CallArgCandidateView> Views;
                        Views.reserve(RawArgs.size());
                        for (std::size_t A = 0U; A < RawArgs.size(); ++A)
                        {
                            CallArgCandidateView View;
                            if (RawArgs[A].Label && RawArgs[A].Label->isIdentifier())
                            {
                                View.Label = RawArgs[A].Label->identifier();
                            }
                            View.RawExpr = RawArgs[A].Value;
                            View.Span = RawArgs[A].Span;
                            if (A < ProbedArgs.size())
                            {
                                View.Type = ProbedArgs[A].Type;
                                View.Category = ProbedArgs[A].Category;
                                View.IsUntypedInt = ProbedArgs[A].isUntypedInt();
                                View.IsUntypedFloat = ProbedArgs[A].isUntypedFloat();
                                View.IsNullPtr = ProbedArgs[A].isNullPtr();
                                if (!ProbedArgs[A].Type.valid() && RawArgs[A].Value != nullptr && frontend::ast::isa<frontend::ast::LambdaExpr>(RawArgs[A].Value))
                                {
                                    View.IsDeferredContextualLambda = true;
                                    View.LambdaIndex = static_cast<std::uint32_t>(A);
                                }
                            }
                            Views.push_back(View);
                        }

                        const ScopeId CallScope = GenericCtx != nullptr ? GenericCtx->CallScope : ScopeId{};
                        DeductionResult Deduced;
                        if (PreDeduced[CandIdx].has_value())
                        {
                            INK_RETURN_IF(PreHardError[CandIdx] || PreWait[CandIdx], std::nullopt);
                            Deduced = std::move(*PreDeduced[CandIdx]);
                        }
                        else
                        {
                            Deduced = Instantiator->deducer().deduceForCall(Skel, HasExplicitGen, HasExplicitGen ? GenericCtx->ExplicitGenericArgs : std::span<const frontend::ast::GenericArg>{}, Views, CallScope, true, GenericCtx != nullptr && static_cast<bool>(GenericCtx->CheckLambda), Source, CallSpan, HostInst);
                            INK_RETURN_IF(Trap.encounteredHardError() || Deduced.Failure == DeductionFailureKind::HardError || Session.queryEngine().hasPendingExpansionWait(), std::nullopt);
                        }
                        if (Deduced.Continuation && GenericCtx != nullptr && GenericCtx->CheckLambda)
                        {
                            std::vector<CallArgCandidateView> CheckedViews = Views;
                            bool LambdaOk = true;
                            for (const auto& LamPos : Deduced.Continuation->Arguments)
                            {
                                const auto SourceIndex = LamPos.ExpandedArgument + Offset;
                                if (ConflictingLambdaArgs.contains(SourceIndex))
                                {
                                    LambdaOk = false;
                                    break;
                                }
                                if (!LamPos.ExpectedType.has_value())
                                {
                                    LambdaOk = false;
                                    break;
                                }
                                auto CacheIt = CheckedLambdaCache.find(SourceIndex);
                                if (CacheIt == CheckedLambdaCache.end())
                                {
                                    auto Checked = GenericCtx->CheckLambda(SourceIndex, *LamPos.ExpectedType);
                                    INK_RETURN_IF(Trap.encounteredHardError(), std::nullopt);
                                    if (!Checked || Checked->isError())
                                    {
                                        LambdaOk = false;
                                        break;
                                    }
                                    CacheIt = CheckedLambdaCache.emplace(SourceIndex, std::move(*Checked)).first;
                                }
                                LocalProbed[LamPos.ExpandedArgument] = CacheIt->second;
                                CheckedViews[LamPos.ExpandedArgument].Type = CacheIt->second.Type;
                                CheckedViews[LamPos.ExpandedArgument].IsDeferredContextualLambda = false;
                            }
                            if (!LambdaOk)
                            {
                                LayerFailures.push_back({Header, CallSpan, "contextual lambda deduction failed"});
                                continue;
                            }
                            Deduced = Instantiator->deducer().finishDeductionAfterLambdaBarrier(Skel, std::move(Deduced), CheckedViews, CallScope, true, Source, CallSpan);
                            INK_RETURN_IF(Trap.encounteredHardError() || Deduced.Failure == DeductionFailureKind::HardError, std::nullopt);
                        }
                        if (!Deduced.succeeded())
                        {
                            LayerFailures.push_back({Header, CallSpan, "template argument deduction or constraint failed"});
                            continue;
                        }
                        SelectedInstanceKey = Instantiator->internMonomorphKey(HostInst, CandDef, Deduced.CanonicalArgs, Deduced.ForwardModes);
                        auto InstSig = Instantiator->instantiateFunctionSignature(CandDef, *SelectedInstanceKey, ModuleId{CandDef.ModuleIndex}, Source, CallSpan, true);
                        INK_RETURN_IF(Trap.encounteredHardError(), std::nullopt);
                        if (!InstSig.has_value() || *InstSig == nullptr)
                        {
                            LayerFailures.push_back({Header, CallSpan, "template signature instantiation failed"});
                            continue;
                        }
                        Detail = *InstSig;
                    }
                    else
                    {
                        if (Session.findFunctionDetail(CandDef, HostInst) == nullptr && Types != nullptr && Header->AstDecl != nullptr && Header->AstDecl->getKind() == frontend::ast::DeclKind::Func)
                        {
                            static_cast<void>(Types->resolveFuncSignature(CandDef, HostInst));
                        }
                        Detail = Session.readFunctionSignature(CandDef, Source, CallSpan, HostInst);
                    }
                    INK_RETURN_IF(Trap.encounteredHardError(), std::nullopt);
                    if (Detail == nullptr)
                    {
                        continue;
                    }

                    const std::uint32_t CandOrdinal = NextObserverOrdinal++;
                    Match.ObserverOrdinal = CandOrdinal;
                    if (Observer != nullptr)
                    {
                        std::vector<CallArgumentBinding> ObservedBindings;
                        std::optional<std::uint32_t> NextParam;
                        computeObservedBindings(Detail->Signature, RawArgs, Offset, ObservedBindings, NextParam);
                        Observer->onCandidate(CandOrdinal, CandDef, Detail->Signature, ObservedBindings, NextParam);
                    }

                    auto& Plan = Match.Plan;
                    Plan.Header = Header;
                    Plan.Detail = Detail;
                    Plan.InstanceKey = SelectedInstanceKey;
                    Plan.ConsumesFirstArgument = QualifiedInstance;
                    if (QualifiedInstance)
                    {
                        const auto ReceiverRank = matchArgument(AllProbed.front(), Detail->Signature.CanonicalSig.ReceiverType, Source, AllArgs.front().Span, false).Rank;
                        if (ReceiverRank == ConversionRank::Inviable)
                        {
                            LayerFailures.push_back({Header, AllArgs.front().Span, "cannot bind the qualified receiver"});
                            continue;
                        }
                        Match.Ranks.push_back(ReceiverRank);
                    }

                    // Stage check: comptime func cannot be called from runtime context.
                    if (Header->IsComptime && !InComptimeContext)
                    {
                        LayerFailures.push_back({Header, CallSpan, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaComptimeFuncCalledInRuntime>(CallSpan, CalleeName).source(Source).build()});
                        continue;
                    }

                    if (auto Binding = bindArguments(Session, Plan, RawArgs, Source, CallSpan); !Binding)
                    {
                        LayerFailures.push_back(std::move(Binding.error()));
                        continue;
                    }
                    Match.DefaultsUsed = std::count(Plan.ParamToEvalOrderMap.begin(), Plan.ParamToEvalOrderMap.end(), DirectCallPlan::UseDefault);
                    for (std::size_t I = 0; I < Plan.Arguments.size(); ++I)
                    {
                        auto& Arg = Plan.Arguments[I];
                        const auto& Probed = LocalProbed[I];
                        if (Arg.Conversion.Rank == ConversionRank::CVariadic)
                        {
                            const auto Span = RawArgs[I].Span;
                            const auto Abi = Plan.Detail->Signature.CanonicalSig.Abi;
                            auto VarPlan = matchVariadicArgument(Probed, Abi, Source, Span);
                            INK_RETURN_IF(Trap.encounteredHardError(), std::nullopt);
                            if (!VarPlan)
                            {
                                LayerFailures.push_back({Header, Span, std::move(VarPlan.error())});
                                break;
                            }
                            Arg.ParameterType = Probed.Type;
                            Arg.Conversion = std::move(*VarPlan);
                        }
                        else
                        {
                            const auto Contextual = Probe ? Probe(I + Offset, Arg.ParameterType) : std::nullopt;
                            INK_RETURN_IF(Trap.encounteredHardError(), std::nullopt);
                            Arg.Conversion = Contextual ? *Contextual : matchArgument(Probed, Arg.ParameterType, Source, RawArgs[I].Span, true);
                            INK_RETURN_IF(Trap.encounteredHardError(), std::nullopt);
                            if (Arg.Conversion.Rank == ConversionRank::Inviable)
                            {
                                Match.Diags->Failures = Trap.takeDiagnostics();
                                const auto& Errors = Match.Diags->Failures;
                                const auto Span = Errors.empty() ? RawArgs[I].Span : Errors.front().Span;
                                const auto Reason = Errors.empty() ? "cannot bind to '" + formatTypeName(Session, Arg.ParameterType) + "'" : Errors.front().Summary;
                                LayerFailures.push_back({Header, Span, "argument " + std::to_string(I + 1U) + " " + Reason});
                                break;
                            }
                        }
                        Match.Ranks.push_back(Arg.Conversion.Rank);
                    }
                    if (Match.Ranks.size() == AllArgs.size() && !Trap.trappedSfinaeFailure())
                    {
                        if (Receiver)
                        {
                            const bool MutableToValue = !Detail->Signature.ReceiverIsMutRef && Receiver->category() == hir::PlaceCategory::MutablePlace;
                            Match.Ranks.push_back(MutableToValue ? ConversionRank::MutableToValue : ConversionRank::Exact);
                        }
                        const DeclAttrSummary* EffAttrs = Session.effectiveDecodedAttrs(Header->Def, Match.Plan.InstanceKey);
                        if (EffAttrs != nullptr && EffAttrs->IsDeprecated)
                        {
                            Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnDeprecatedUse>(Source, CallSpan, CalleeName, EffAttrs->DeprecatedMessage);
                        }
                        Viable.push_back(std::move(Match));
                    }
                }

                INK_RETURN_IF(Session.options().Cancel.isCancelled() || Session.queryEngine().hasPendingExpansionWait(), std::nullopt);
                if (Batch.needsRetry())
                {
                    continue;
                }
                if (Viable.empty())
                {
                    // Retain read dependencies from rejected layer candidates while discarding private warnings, then advance to the next layer.
                    if (!Batch.finish(nullptr))
                    {
                        continue;
                    }
                    for (auto& Failure : LayerFailures)
                    {
                        AllFailures.push_back(std::move(Failure));
                    }
                    break;
                }

                // A viable candidate exists in this layer: stop searching lower layers even on ambiguity.
                const auto Best = chooseBestCandidate(Viable);
                if (!Best)
                {
                    if (!Batch.finish(nullptr))
                    {
                        continue;
                    }
                    INK_RETURN_IF(!DiagnoseUnavailable, std::nullopt);
                    std::vector<core::DiagnosticRelatedInformation> Notes;
                    for (const auto& Cand : Viable)
                    {
                        if (Cand.Plan.Header == nullptr)
                        {
                            continue;
                        }
                        const auto* Mod = Session.getModule(ModuleId{Cand.Plan.Header->Def.ModuleIndex});
                        const std::string Desc = Mod ? "candidate from module '" + std::string(Mod->canonicalPath()) + "'" : "candidate";
                        Notes.push_back({core::DiagnosticRelatedKind::ConflictCandidate, Cand.Plan.Header->Origin.Source, Cand.Plan.Header->Origin.Span, {{core::DiagnosticArgumentName::FunctionName, std::string(CalleeName)}, {core::DiagnosticArgumentName::Description, Desc}}});
                    }
                    Session.diagEmitter().emitError<core::DiagnosticKind::SemaAmbiguousOverload>(Source, CallSpan, Notes, CalleeName);
                    return std::nullopt;
                }

                auto& Winner = Viable[*Best];
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), std::nullopt);
                // Predicates retain reads and hard errors, but do not call the selected
                // method or commit speculative diagnostics and candidate-local writes.
                if (!DiagnoseUnavailable)
                {
                    auto& Plan = Winner.Plan;
                    Plan.ProbedReturnType = Plan.Detail->Signature.CanonicalSig.ReturnType;
                    Plan.ProbedConstReceiver = Plan.Detail->Signature.ReceiverIsConstRef;
                    Plan.Detail = nullptr;
                    INK_RETURN_IF(!Batch.finish(nullptr), std::nullopt);
                    if (Observer != nullptr)
                    {
                        Observer->onSelection(Winner.ObserverOrdinal);
                    }
                    return std::move(Plan);
                }
                if (!Batch.finish(Winner.Diags))
                {
                    continue;
                }
                if (Observer != nullptr)
                {
                    Observer->onSelection(Winner.ObserverOrdinal);
                }

                return std::move(Winner.Plan);
            }
        }

        INK_RETURN_IF(!DiagnoseUnavailable || Session.queryEngine().hasPendingExpansionWait(), std::nullopt);
        if (NoViable)
        {
            NoViable();
            return std::nullopt;
        }
        diagnoseRejectedCandidates(Session, CalleeName, Source, CallSpan, AllFailures);
        return std::nullopt;
    }
} // namespace ink::sema
