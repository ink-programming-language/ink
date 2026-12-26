#include "ink/sema/check/overload_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/name/name_pool.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/arg_binder.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <deque>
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

        struct CandidateFailure
        {
                const SemDeclHeader* Header;
                core::SourceRange Span;
                std::variant<std::string, core::Diagnostic> Reason;
        };

        CandidateFailure bindingFailure(const DirectCallPlan& Plan, const ArgBindResult& Bound, std::span<const ParamBindSpec> Specs, std::span<const frontend::ast::Argument> Args, core::SourceId Source, core::SourceRange CallSpan)
        {
            const FormattedArgBindError Formatted = formatArgBindError(Bound, Specs, Args, CallSpan);
            if (Bound.Error == ArgBindErrorKind::UnsupportedPackExpansion)
            {
                return {Plan.Header, Formatted.Span, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUnsupportedSyntax>(Formatted.Span, Formatted.Message).source(Source).build()};
            }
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
                    Session.diagEmitter().emitError<core::DiagnosticKind::SemaNoMatchingOverload>(Source, Failure.Span, {}, CalleeName, std::get<std::string>(Failure.Reason));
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
            if (Arg.isUntypedInt())
            {
                return "comptime_int";
            }
            if (Arg.isNullPtr() || Arg.Type == Session.typeTable().builtinUntypedNullptr())
            {
                return "nullptr";
            }
            return std::nullopt;
        }

        std::expected<void, CandidateFailure> bindArguments(DirectCallPlan& Plan, std::span<const frontend::ast::Argument> Args, core::SourceId Source, core::SourceRange CallSpan)
        {
            const auto& Signature = Plan.Detail->Signature;
            const auto& Params = Signature.Params;
            std::vector<ParamBindSpec> Specs;
            Specs.reserve(Params.size());
            for (const SemParamDetail& Param : Params)
            {
                Specs.push_back(ParamBindSpec{.Name = Param.Name, .IsAnonymous = Param.IsAnonymous, .HasDefault = Param.HasDefaultExpr});
            }
            auto Bound = bindArgumentsToParams(Specs, Args, Signature.CanonicalSig.IsCVariadic);
            if (!Bound.ok())
            {
                return std::unexpected(bindingFailure(Plan, Bound, Specs, Args, Source, CallSpan));
            }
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
            }

            return Winners.size() == 1U ? std::optional{Winners.front()} : std::nullopt;
        }
    } // namespace

    OverloadResolver::OverloadResolver(SemaSession& Session, FfiValidator& Ffi)
        : Session(Session),
          Ffi(Ffi)
    {
    }

    ConversionPlan OverloadResolver::matchVariadicArgument(const CheckedExprResult& Value, hir::AbiKind Abi, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const
    {
        if (const auto Invalid = invalidVariadicType(Session, Value))
        {
            if (EmitDiag)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidCVariadicArg>(Source, Span, {}, *Invalid));
            }
            return {};
        }

        ConversionPlan Plan{ConversionRank::CVariadic, IdentityConversion{}};
        if ((Value.conditional() || Value.shift()) && Value.Type != Session.typeTable().builtinUntypedNullptr())
        {
            const ConversionPlan DefaultPlan = ConversionChecker(Session).checkImplicitConversion(Value, Value.Type, Source, Span, false);
            if (DefaultPlan.Rank == ConversionRank::Inviable)
            {
                if (EmitDiag)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow>(Source, Span, {}));
                }
                return {};
            }
            Plan.Action = DefaultPlan.Action;
        }

        if (!Value.isUntypedFloat() && !Value.IsDivergent)
        {
            if (EmitDiag)
            {
                if (!Ffi.checkFfiSafety(Value.Type, Abi, false, Source, Span))
                {
                    return {};
                }
            }
            else if (!Ffi.isFfiSafe(Value.Type, Abi, false, Source, Span))
            {
                return {};
            }
        }
        return Plan;
    }

    bool OverloadResolver::promoteVariadicArg(const CheckedExprResult& Arg, hir::AbiKind Abi, const hir::HirExpr*& OutExpr, hir::HirBuilder& Builder, core::SourceId Source, core::SourceRange Span) const
    {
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
            if (!Ffi.checkFfiSafety(EffectiveType, Abi, false, Source, Span))
            {
                return false;
            }
        }

        const hir::SemType& Info = Session.typeTable().get(EffectiveType);
        const std::uint32_t CIntBits = Session.target().cIntBitWidth();
        const hir::TypeId CIntType = Session.typeTable().builtinInt(static_cast<std::uint16_t>(CIntBits), hir::Signedness::Signed);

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

    bool OverloadResolver::validateAndPromoteVariadicArg(const CheckedExprResult& Arg, hir::AbiKind Abi, const hir::HirExpr*& OutExpr, hir::HirBuilder& Builder, core::SourceId Source, core::SourceRange Span) const
    {
        if (matchVariadicArgument(Arg, Abi, Source, Span, true).Rank == ConversionRank::Inviable)
        {
            return false;
        }
        return promoteVariadicArg(Arg, Abi, OutExpr, Builder, Source, Span);
    }

    ConversionPlan OverloadResolver::matchArgument(const CheckedExprResult& Value, hir::TypeId ParameterType, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const
    {
        const auto& Type = Session.typeTable().get(ParameterType);
        const bool IsRef = Type.Kind == hir::SemTypeKind::Reference;
        const auto Target = IsRef ? Type.ElementType : ParameterType;
        const ConversionChecker Checker(Session);
        if (IsRef && !Type.IsConstQual && !Value.IsDivergent)
        {
            if (Checker.checkMutableRefBinding(Value, Target, Source, Span, EmitDiag))
            {
                return {ConversionRank::Exact, IdentityConversion{}};
            }
            return {};
        }
        return Checker.checkImplicitConversion(Value, Target, Source, Span, EmitDiag);
    }

    std::optional<DirectCallPlan> OverloadResolver::resolveDirectCall(std::string_view CalleeName, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan)
    {
        CandidateBatch Batch{Session.queryEngine(), {}};
        std::vector<CandidateMatch> Viable;
        std::vector<CandidateFailure> Failures;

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
                Failures.push_back({Header, CallSpan, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaComptimeFuncCalledInRuntime>(CallSpan, CalleeName).source(Source).build()});
                continue;
            }

            if (auto Binding = bindArguments(Plan, RawArgs, Source, CallSpan); !Binding)
            {
                Failures.push_back(std::move(Binding.error()));
                continue;
            }
            Match.DefaultsUsed = std::count(Plan.ParamToEvalOrderMap.begin(), Plan.ParamToEvalOrderMap.end(), DirectCallPlan::UseDefault);
            for (std::size_t I = 0; I < Plan.Arguments.size(); ++I)
            {
                auto& Arg = Plan.Arguments[I];
                const auto& Probed = ProbedArgs[I];
                if (Arg.Conversion.Rank == ConversionRank::CVariadic)
                {
                    const auto Span = RawArgs[I].Span;
                    const auto Abi = Plan.Detail->Signature.CanonicalSig.Abi;
                    const bool SingleCandidate = Candidates.size() == 1U;
                    // Validate variadic argument once and preserve the conversion action (e.g. deferred conditional/shift default) for materialization.
                    const ConversionPlan VarPlan = matchVariadicArgument(Probed, Abi, Source, Span, false);
                    if (VarPlan.Rank == ConversionRank::Inviable)
                    {
                        if (const auto Invalid = invalidVariadicType(Session, Probed))
                        {
                            Failures.push_back({Header, Span, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaInvalidCVariadicArg>(Span, *Invalid).source(Source).build()});
                            break;
                        }
                        if ((Probed.conditional() || Probed.shift()) && Probed.Type != Session.typeTable().builtinUntypedNullptr() && ConversionChecker(Session).checkImplicitConversion(Probed, Probed.Type, Source, Span, false).Rank == ConversionRank::Inviable)
                        {
                            Failures.push_back({Header, Span, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow>(Span).source(Source).build()});
                            break;
                        }
                        if (SingleCandidate)
                        {
                            static_cast<void>(Ffi.checkFfiSafety(Probed.Type, Abi, false, Source, Span));
                            return std::nullopt;
                        }
                        Failures.push_back({Header, Span, "variadic argument " + std::to_string(I + 1U) + " of type '" + formatTypeName(Session, Probed.Type) + "' is not FFI-safe"});
                        break;
                    }
                    Arg.ParameterType = Probed.Type;
                    Arg.Conversion = VarPlan;
                }
                else
                {
                    Arg.Conversion = matchArgument(Probed, Arg.ParameterType, Source, RawArgs[I].Span, true);
                    if (Arg.Conversion.Rank == ConversionRank::Inviable)
                    {
                        Match.Diags->Failures = Trap.takeDiagnostics();
                        const auto& Errors = Match.Diags->Failures;
                        const auto Span = Errors.empty() ? RawArgs[I].Span : Errors.front().Span;
                        const auto Reason = Errors.empty() ? "cannot bind to '" + formatTypeName(Session, Arg.ParameterType) + "'" : Errors.front().Summary;
                        Failures.push_back({Header, Span, "argument " + std::to_string(I + 1U) + " " + Reason});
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
            diagnoseRejectedCandidates(Session, CalleeName, Source, CallSpan, Failures);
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
