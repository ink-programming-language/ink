#include "ink/sema/check/overload_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <deque>
#include <limits>
#include <string>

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
            if (LeftBetter && !RightBetter)
            {
                return -1;
            }
            if (RightBetter && !LeftBetter)
            {
                return 1;
            }
            return 0;
        }

        struct CandidateMatch
        {
                DirectCallPlan Plan;
                std::vector<ConversionRank> Ranks;
                std::size_t DefaultsUsed = 0;
                CandidateDiagnostics* Diags = nullptr;
        };

        // The query engine keys tentative reads and writes by diagnostics address.
        struct CandidateBatch
        {
                QueryEngine& Queries;
                std::deque<CandidateDiagnostics> Pending;

                void finish(CandidateDiagnostics* Winner)
                {
                    for (auto& Candidate : Pending)
                    {
                        Queries.finishCandidateEffects(Candidate, &Candidate == Winner);
                    }
                    Pending.clear();
                }

                ~CandidateBatch()
                {
                    finish(nullptr);
                }
        };

        bool bindArguments(DirectCallPlan& Plan, std::span<const frontend::ast::Argument> Args)
        {
            const auto& Signature = Plan.Detail->Signature;
            const auto& Params = Signature.Params;
            Plan.ParamToEvalOrderMap.assign(Params.size(), DirectCallPlan::UseDefault);
            Plan.Arguments.resize(Args.size());
            bool SeenNamed = false;
            for (std::size_t I = 0; I < Args.size(); ++I)
            {
                std::size_t Param = I;
                if (const auto& Label = Args[I].Label)
                {
                    SeenNamed = true;
                    if (!Label->isIdentifier())
                    {
                        return false;
                    }
                    const auto It = std::find_if(Params.begin(), Params.end(), [&](const SemParamDetail& Item)
                                                 {
                                                     return !Item.IsAnonymous && Item.Name == Label->identifier();
                                                 });
                    if (It == Params.end())
                    {
                        return false;
                    }
                    Param = static_cast<std::size_t>(It - Params.begin());
                }
                else if (SeenNamed)
                {
                    return false;
                }
                else if (Param >= Params.size())
                {
                    if (!Signature.CanonicalSig.IsCVariadic)
                    {
                        return false;
                    }
                    Plan.VariadicEvalIndices.push_back(static_cast<std::uint32_t>(I));
                    Plan.Arguments[I].Conversion.Rank = ConversionRank::CVariadic;
                    continue;
                }

                if (Plan.ParamToEvalOrderMap[Param] != DirectCallPlan::UseDefault)
                {
                    return false;
                }
                Plan.ParamToEvalOrderMap[Param] = static_cast<std::uint32_t>(I);
                Plan.Arguments[I].ParameterType = Params[Param].Type;
            }
            for (std::size_t P = 0; P < Params.size(); ++P)
            {
                if (Plan.ParamToEvalOrderMap[P] == DirectCallPlan::UseDefault && !Params[P].HasDefaultExpr)
                {
                    return false;
                }
            }
            return true;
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
            }

            return Winners.size() == 1U ? std::optional{Winners.front()} : std::nullopt;
        }
    } // namespace

    OverloadResolver::OverloadResolver(SemaSession& Session, FfiValidator& Ffi)
        : Session(Session),
          Ffi(Ffi)
    {
    }

    bool OverloadResolver::validateAndPromoteVariadicArg(const CheckedExprResult& Arg, const hir::HirExpr*& OutExpr, hir::HirBuilder& Builder, core::SourceId Source, core::SourceRange Span) const
    {
        if (Arg.isUntypedInt())
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidCVariadicArg>(Source, Span, {}, "comptime_int"));
            return false;
        }
        if (Arg.isNullPtr() || Arg.Type == Session.typeTable().builtinUntypedNullptr())
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidCVariadicArg>(Source, Span, {}, "nullptr"));
            return false;
        }

        hir::TypeId EffectiveType = Arg.Type;
        const hir::HirExpr* Expr = Arg.expression();
        if (Arg.isUntypedFloat())
        {
            UntypedNumericEvaluator NumEval(Session);
            const hir::TypeId F64 = Session.typeTable().builtinFloat(64U);
            const auto Narrowed = NumEval.narrowUntypedToConcrete(*Arg.untyped(), F64, Source, Span, true);
            if (!Narrowed.has_value())
            {
                return false;
            }
            EffectiveType = F64;
            Expr = Builder.buildConstVal(*Narrowed, F64, hir::PlaceCategory::Rvalue, Span);
        }

        if (!Ffi.checkFfiSafety(EffectiveType, hir::AbiKind::C, false, Source, Span))
        {
            return false;
        }

        const hir::SemType& Info = Session.typeTable().get(EffectiveType);
        const std::uint32_t CIntBits = Session.target().cIntBitWidth();
        const hir::TypeId CIntType = Session.typeTable().builtinInt(static_cast<std::uint16_t>(CIntBits), true);

        if (Info.Kind == hir::SemTypeKind::Float32)
        {
            const hir::TypeId F64 = Session.typeTable().builtinFloat(64U);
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
        const auto Target = IsRef ? Type.ElementType : ParameterType;
        if (IsRef && !Type.IsConstQual && !Value.IsDivergent)
        {
            if (Value.Category == hir::PlaceCategory::MutablePlace && Value.Type == Target)
            {
                return {ConversionRank::Exact, IdentityConversion{}};
            }
            if (EmitDiag)
            {
                if (Value.Category != hir::PlaceCategory::MutablePlace)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Source, Span, {}, "mutable reference requires a mutable place"));
                }
                else
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaTypeMismatch>(Source, Span, {}, formatTypeName(Session, Target), formatTypeName(Session, Value.Type)));
                }
            }
            return {};
        }
        return ConversionChecker(Session).checkImplicitConversion(Value, Target, Source, Span, EmitDiag);
    }

    std::optional<DirectCallPlan> OverloadResolver::resolveDirectCall(std::string_view CalleeName, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan)
    {
        CandidateBatch Batch{Session.queryEngine(), {}};
        std::vector<CandidateMatch> Viable;

        for (const hir::DefId CandDef : Candidates)
        {
            const SemDeclHeader* Header = Session.findLoadedDeclHeader(CandDef);
            const SemFunctionDetail* Detail = Session.readFunctionSignature(CandDef, Source, CallSpan);
            if (Header == nullptr || Detail == nullptr)
            {
                continue;
            }

            CandidateMatch Match;
            auto& Plan = Match.Plan;
            Plan.Header = Header;
            Plan.Detail = Detail;

            if (Session.options().Cancel.isCancelled())
            {
                return std::nullopt;
            }
            Match.Diags = &Batch.Pending.emplace_back();
            CandidateEffectScope EffectScope(Session.diagEmitter(), *Match.Diags);
            SfinaeDiagTrap Trap(Session.diagEmitter());

            // Stage check: comptime func cannot be called from runtime context.
            if (Header->IsComptime && !InComptimeContext)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeFuncCalledInRuntime>(Source, CallSpan, {}, std::string(CalleeName)));
                continue;
            }

            if (!bindArguments(Plan, RawArgs))
            {
                continue;
            }
            Match.DefaultsUsed = std::count(Plan.ParamToEvalOrderMap.begin(), Plan.ParamToEvalOrderMap.end(), DirectCallPlan::UseDefault);
            for (std::size_t I = 0; I < Plan.Arguments.size(); ++I)
            {
                auto& Arg = Plan.Arguments[I];
                const auto& Probed = ProbedArgs[I];
                if (Arg.Conversion.Rank == ConversionRank::CVariadic)
                {
                    if (Probed.isUntypedInt() || Probed.Type == Session.typeTable().builtinUntypedNullptr())
                    {
                        break;
                    }
                }
                else
                {
                    Arg.Conversion = matchArgument(Probed, Arg.ParameterType, Source, RawArgs[I].Span, false);
                    if (Arg.Conversion.Rank == ConversionRank::Inviable)
                    {
                        break;
                    }
                }
                Match.Ranks.push_back(Arg.Conversion.Rank);
            }
            if (Match.Ranks.size() == RawArgs.size() && !Trap.trappedSfinaeFailure() && !Trap.encounteredHardError())
            {
                Viable.push_back(std::move(Match));
            }
        }

        if (Viable.empty())
        {
            // Give a specific C-variadic diagnostic if the sole candidate is C-variadic and failed on a variadic arg.
            if (Candidates.size() == 1U)
            {
                const SemFunctionDetail* SingleFn = Session.readFunctionSignature(Candidates[0], Source, CallSpan);
                const SemDeclHeader* SingleHdr = Session.findLoadedDeclHeader(Candidates[0]);
                if (SingleHdr != nullptr && SingleHdr->IsComptime && !InComptimeContext)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeFuncCalledInRuntime>(Source, CallSpan, {}, std::string(CalleeName)));
                    return std::nullopt;
                }
                if (SingleFn != nullptr && SingleFn->Signature.CanonicalSig.IsCVariadic && RawArgs.size() > SingleFn->Signature.Params.size())
                {
                    for (std::size_t I = SingleFn->Signature.Params.size(); I < RawArgs.size(); ++I)
                    {
                        if (ProbedArgs[I].isUntypedInt())
                        {
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidCVariadicArg>(Source, RawArgs[I].Span, {}, "comptime_int"));
                            return std::nullopt;
                        }
                        if (ProbedArgs[I].isNullPtr() || ProbedArgs[I].Type == Session.typeTable().builtinUntypedNullptr())
                        {
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidCVariadicArg>(Source, RawArgs[I].Span, {}, "nullptr"));
                            return std::nullopt;
                        }
                    }
                }
            }
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaNoMatchingOverload>(Source, CallSpan, {}, std::string(CalleeName), "no viable candidate"));
            return std::nullopt;
        }

        const auto Best = chooseBestCandidate(Viable);
        if (!Best)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaAmbiguousOverload>(Source, CallSpan, {}, std::string(CalleeName)));
            return std::nullopt;
        }

        auto& Winner = Viable[*Best];
        if (Session.options().Cancel.isCancelled())
        {
            return std::nullopt;
        }
        Batch.finish(Winner.Diags);

        // Emit deprecated warning if target is #[deprecated].
        if (Winner.Plan.Header != nullptr && Winner.Plan.Header->DecodedAttrs != nullptr && Winner.Plan.Header->DecodedAttrs->IsDeprecated)
        {
            static_cast<void>(Session.diagEmitter().emitWarning<core::DiagnosticKind::SemaWarnDeprecatedUse>(Source, CallSpan, {}, std::string(CalleeName), Winner.Plan.Header->DecodedAttrs->DeprecatedMessage));
        }

        return std::move(Winner.Plan);
    }
} // namespace ink::sema
