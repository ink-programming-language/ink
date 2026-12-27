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
                if (const auto OwnerType = Session.typeTable().findNominal(Plan.Header->OwnerDef))
                {
                    if (const auto* Hier = Session.findNominalHierarchy(*OwnerType))
                    {
                        for (std::size_t S = 0U; S < Hier->MethodSlots.size() && S < Hier->VirtualIntroDecls.size(); ++S)
                        {
                            if (Hier->MethodSlots[S].MethodDef == Plan.Header->Def && Hier->VirtualIntroDecls[S].MethodDef != Plan.Header->Def)
                            {
                                if (const auto* Intro = Session.findFunctionDetail(Hier->VirtualIntroDecls[S].MethodDef))
                                {
                                    DefaultSource = Intro;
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
            }

            INK_RETURN_IF(Winners.size() != 1U, std::nullopt);
            return Winners.front();
        }
    } // namespace

    OverloadResolver::OverloadResolver(SemaSession& Session, FfiValidator& Ffi)
        : Session(Session),
          Ffi(Ffi)
    {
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

    std::optional<DirectCallPlan> OverloadResolver::resolveDirectCall(std::string_view CalleeName, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan, bool DiagnoseUnavailable, const hir::HirExpr* Receiver, const ArgumentProbe& Probe, const std::function<void()>& NoViable)
    {
        const std::vector<hir::DefId> SingleLayer(Candidates.begin(), Candidates.end());
        return resolveLayeredCall(CalleeName, std::span(&SingleLayer, 1U), RawArgs, ProbedArgs, InComptimeContext, Source, CallSpan, DiagnoseUnavailable, Receiver, Probe, NoViable);
    }

    std::optional<DirectCallPlan> OverloadResolver::resolveLayeredCall(std::string_view CalleeName, std::span<const std::vector<hir::DefId>> CandidateLayers, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan, bool DiagnoseUnavailable, const hir::HirExpr* Receiver, const ArgumentProbe& Probe, const std::function<void()>& NoViable)
    {
        std::vector<CandidateFailure> AllFailures;
        for (const auto& Layer : CandidateLayers)
        {
            if (Layer.empty())
            {
                continue;
            }
            for (;;)
            {
                CandidateBatch Batch{Session.queryEngine(), {}};
                std::vector<CandidateMatch> Viable;
                std::vector<CandidateFailure> LayerFailures;

                for (const hir::DefId CandDef : Layer)
                {
                    CandidateMatch Match;
                    INK_RETURN_IF(Session.options().Cancel.isCancelled(), std::nullopt);
                    Match.Diags = &Batch.Pending.emplace_back();
                    CandidateEffectScope EffectScope(Session.diagEmitter(), *Match.Diags);
                    SfinaeDiagTrap Trap(Session.diagEmitter());
                    const SemDeclHeader* Header = Session.findLoadedDeclHeader(CandDef);
                    const SemFunctionDetail* Detail = Session.readFunctionSignature(CandDef, Source, CallSpan);
                    INK_RETURN_IF(Trap.encounteredHardError(), std::nullopt);
                    if (Header == nullptr || Detail == nullptr)
                    {
                        continue;
                    }

                    auto& Plan = Match.Plan;
                    Plan.Header = Header;
                    Plan.Detail = Detail;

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
                        const auto& Probed = ProbedArgs[I];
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
                            const auto Contextual = Probe ? Probe(I, Arg.ParameterType) : std::nullopt;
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
                    if (Match.Ranks.size() == RawArgs.size() && !Trap.trappedSfinaeFailure())
                    {
                        if (Receiver)
                        {
                            const bool MutableToValue = !Detail->Signature.ReceiverIsMutRef && Receiver->category() == hir::PlaceCategory::MutablePlace;
                            Match.Ranks.push_back(MutableToValue ? ConversionRank::MutableToValue : ConversionRank::Exact);
                        }
                        if (Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsDeprecated)
                        {
                            Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnDeprecatedUse>(Source, CallSpan, CalleeName, Header->DecodedAttrs->DeprecatedMessage);
                        }
                        Viable.push_back(std::move(Match));
                    }
                }

                INK_RETURN_IF(Session.options().Cancel.isCancelled(), std::nullopt);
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
                INK_RETURN_IF(!DiagnoseUnavailable, std::move(Winner.Plan));
                if (!Batch.finish(Winner.Diags))
                {
                    continue;
                }

                return std::move(Winner.Plan);
            }
        }

        INK_RETURN_IF(!DiagnoseUnavailable, std::nullopt);
        if (NoViable)
        {
            NoViable();
            return std::nullopt;
        }
        diagnoseRejectedCandidates(Session, CalleeName, Source, CallSpan, AllFailures);
        return std::nullopt;
    }
} // namespace ink::sema
