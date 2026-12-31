#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/target_abi.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/qualification.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <cstddef>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    namespace
    {
        std::optional<FfiSafetyResult> checkFunctionAbi(const target::TargetContext& Target, const hir::SemFuncSig& Sig, hir::TypeId Type)
        {
            const target::CallingConvention Convention = hir::toCallingConvention(Sig.Abi);
            INK_RETURN_IF(!Target.supportsCallingConvention(Convention), FfiSafetyResult{false, FfiUnsafeReason::UnsupportedFunctionAbi, Type, Sig.Abi});
            INK_RETURN_IF(Sig.IsCVariadic && !Target.supportsVariadicCallingConvention(Convention), FfiSafetyResult{false, FfiUnsafeReason::UnsupportedFunctionVariadic, Type, Sig.Abi});
            return std::nullopt;
        }

        std::string_view describeFfiUnsafeReason(FfiUnsafeReason Reason) noexcept
        {
            switch (Reason)
            {
            case FfiUnsafeReason::None:
                return {};
            case FfiUnsafeReason::PointerToReference:
                return "pointer to reference is not FFI-safe";
            case FfiUnsafeReason::InkFunctionOrFuncPtr:
                return "Ink function values and func_ptr are not C-ABI compatible";
            case FfiUnsafeReason::UnsupportedFunctionAbi:
                return "function pointer calling convention is not supported by the active target";
            case FfiUnsafeReason::UnsupportedFunctionVariadic:
                return "function pointer calling convention does not support C variadic parameters";
            case FfiUnsafeReason::StringOwnedRaii:
                return "'string' is an Ink-owned RAII type and not FFI-safe";
            case FfiUnsafeReason::ReferenceNotPermitted:
                return "references are not permitted in non-Ink ABI signatures; use pointers";
            case FfiUnsafeReason::BareArrayByValue:
                return "arrays cannot cross a C ABI by value";
            case FfiUnsafeReason::NonMovableByValue:
                return "non-movable values cannot cross a C ABI by value";
            case FfiUnsafeReason::OverAlignedByValue:
                return "target does not support over-aligned aggregates by value";
            case FfiUnsafeReason::NotCAbiCompatible:
                return "type is not C-ABI compatible";
            }
            return "type is not C-ABI compatible";
        }

        using hir::SemTypeKind;
        using hir::TypeId;

        std::optional<FfiSafetyResult> byValueFailure(const SemaSession& Session, TypeId Type, hir::AbiKind Abi)
        {
            const auto& Value = Session.typeTable().get(Type);
            INK_RETURN_IF(Value.Kind == SemTypeKind::Array, FfiSafetyResult{false, FfiUnsafeReason::BareArrayByValue, Type, Abi});
            INK_RETURN_IF(hir::hasTypeFlag(Value.Flags, hir::TypeFlags::IsNonMovable), FfiSafetyResult{false, FfiUnsafeReason::NonMovableByValue, Type, Abi});
            const auto* Layout = Session.findComputedLayout(Type);
            INK_RETURN_IF(Layout && !Layout->EnumStorageType.valid() && !Session.target().supportsOverAlignedByValCAbi(Layout->ByteAlign), FfiSafetyResult{false, FfiUnsafeReason::OverAlignedByValue, Type, Abi});
            return std::nullopt;
        }

        struct SafetyNode
        {
                explicit SafetyNode(TypeId Type)
                    : Type(Type),
                      Result{true, FfiUnsafeReason::None, Type, hir::AbiKind::Ink}
                {
                }

                void reject(FfiUnsafeReason Reason)
                {
                    Result = {false, Reason, Type, hir::AbiKind::Ink};
                }

                void checkPosition(const SemaSession& Session, TypeId Target, hir::AbiKind Abi, bool IsReturn)
                {
                    INK_RETURN_IF(IsReturn && Target == Session.typeTable().builtinVoid());
                    if (const auto Failure = byValueFailure(Session, Target, Abi))
                    {
                        Result = *Failure;
                    }
                    Edges.push_back(Target);
                }

                void expand(const SemaSession& Session)
                {
                    const auto& Types = Session.typeTable();
                    const auto& Value = Types.get(Type);
                    if (hir::hasTypeFlag(Value.Flags, hir::TypeFlags::IsComptimeOnly))
                    {
                        return reject(FfiUnsafeReason::NotCAbiCompatible);
                    }
                    switch (Value.Kind)
                    {
                    case SemTypeKind::Bool:
                    case SemTypeKind::Int:
                    case SemTypeKind::UInt:
                    case SemTypeKind::ISize:
                    case SemTypeKind::USize:
                    case SemTypeKind::Float32:
                    case SemTypeKind::Float64:
                    case SemTypeKind::Char:
                        break;
                    case SemTypeKind::Pointer:
                        {
                            const auto& Pointee = Types.get(Value.ElementType);
                            INK_RETURN_IF(Pointee.Kind == SemTypeKind::Reference, reject(FfiUnsafeReason::PointerToReference));
                            if (!hir::hasTypeFlag(Pointee.Flags, hir::TypeFlags::IsOpaqueFfi))
                            {
                                Edges.push_back(Value.ElementType);
                            }
                            break;
                        }
                    case SemTypeKind::Array:
                        INK_RETURN_IF(Value.ArrayCount == 0U, reject(FfiUnsafeReason::NotCAbiCompatible));
                        Edges.push_back(Value.ElementType);
                        break;
                    case SemTypeKind::Function:
                        {
                            const auto* Sig = Value.FuncSig;
                            INK_RETURN_IF(!Sig || Sig->Spelling != frontend::ast::FuncTypeSpelling::Func || Sig->Abi == hir::AbiKind::Ink, reject(FfiUnsafeReason::InkFunctionOrFuncPtr));
                            if (const auto Failure = checkFunctionAbi(Session.target(), *Sig, Type))
                            {
                                Result = *Failure;
                                return;
                            }
                            const hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
                            if (const auto Unmapped = Classifier.findUnmappedUnionTail(*Sig))
                            {
                                Result = FfiSafetyResult{false, FfiUnsafeReason::NotCAbiCompatible, Unmapped->Type, Sig->Abi};
                                return;
                            }
                            Result.OffendingAbi = Sig->Abi;
                            for (const auto& Param : Sig->Params)
                            {
                                checkPosition(Session, Param.Type, Sig->Abi, false);
                            }
                            checkPosition(Session, Sig->ReturnType, Sig->Abi, true);
                            break;
                        }
                    case SemTypeKind::Nominal:
                    case SemTypeKind::NominalInstance:
                        {
                            const auto* Info = Session.layoutTable().findNominalInfo(Type);
                            const auto* Layout = Session.findComputedLayout(Type);
                            INK_RETURN_IF(!Info || !Layout || hir::hasTypeFlag(Value.Flags, hir::TypeFlags::IsClass | hir::TypeFlags::IsInterface), reject(FfiUnsafeReason::NotCAbiCompatible));
                            if (Info->EnumTagType.valid())
                            {
                                const auto* Attrs = Session.effectiveDecodedAttrs(Value.NominalDef, Value.InstanceKey);
                                INK_RETURN_IF(Info->EnumVariants.empty() || (!Layout->IsReprC && (!Attrs || !Attrs->ExplicitEnumTagType.valid())), reject(FfiUnsafeReason::NotCAbiCompatible));
                                Edges.push_back(Info->EnumTagType);
                                break;
                            }
                            INK_RETURN_IF(!Layout->IsReprC || Info->Fields.empty() || Info->HasUserCopyCtor || Info->HasUserDeinit, reject(FfiUnsafeReason::NotCAbiCompatible));
                            INK_RETURN_IF(Layout->IsUnion && !hir::hasTypeFlag(Value.Flags, hir::TypeFlags::IsPlainUnion), reject(FfiUnsafeReason::NotCAbiCompatible));
                            for (const auto& Field : Info->Fields)
                            {
                                Edges.push_back(Field.FieldType);
                            }
                            break;
                        }
                    case SemTypeKind::String:
                        return reject(FfiUnsafeReason::StringOwnedRaii);
                    case SemTypeKind::Reference:
                        return reject(FfiUnsafeReason::ReferenceNotPermitted);
                    default:
                        return reject(FfiUnsafeReason::NotCAbiCompatible);
                    }
                }

                TypeId Type;
                FfiSafetyResult Result;
                std::vector<TypeId> Edges;
        };
    } // namespace

    FfiValidator::FfiValidator(SemaSession& Session)
        : Session(Session)
    {
    }

    std::optional<FfiSafetyResult> FfiValidator::queryFfiSafety(hir::TypeId Type, core::SourceId Source, core::SourceRange Span)
    {
        INK_RETURN_IF(!Type.valid() || Type == Session.typeTable().builtinError(), std::nullopt);

        const auto ReadCached = [&]()
        {
            return Session.findFfiSafetyResult(Type);
        };
        const auto Compute = [&]() -> QueryOutcome
        {
            INK_RETURN_IF(Session.findFfiSafetyResult(Type).has_value(), QueryOutcome::Success);

            const auto Result = computeFfiSafety(Type, Source, Span);
            INK_RETURN_IF(!Result, QueryOutcome::Failure);
            Session.storeFfiSafetyResult(Type, *Result);
            return QueryOutcome::Success;
        };
        const auto OnFailure = []() -> std::optional<FfiSafetyResult>
        {
            return std::nullopt;
        };
        return runQuery(Session.queryEngine(), QueryKey::makeType(QueryKind::FfiSafetyCheck, Type), Source, Span, ReadCached, Compute, OnFailure);
    }

    std::optional<FfiSafetyResult> FfiValidator::computeFfiSafety(hir::TypeId Type, core::SourceId Source, core::SourceRange Span)
    {
        auto& Queries = Session.queryEngine();
        std::deque<SafetyNode> Nodes;
        std::unordered_map<TypeId, std::size_t> Indices;
        std::vector<std::vector<std::size_t>> Predecessors;
        std::vector<std::optional<std::size_t>> Failures;
        const auto AddNode = [&](TypeId Next)
        {
            const auto [Iter, Added] = Indices.emplace(Next, Nodes.size());
            if (Added)
            {
                Nodes.emplace_back(Next);
                Predecessors.emplace_back();
                Failures.emplace_back();
            }
            return Iter->second;
        };
        const auto SafetyKey = [](TypeId Target)
        {
            return QueryKey::makeType(QueryKind::FfiSafetyCheck, Target);
        };

        AddNode(Type);
        for (std::size_t I = 0U; I < Nodes.size(); ++I)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), std::nullopt);
            auto& Node = Nodes[I];
            if (I != 0U && Queries.statusOf(SafetyKey(Node.Type)) == QueryStatus::Failed)
            {
                // An earlier hard query failure is distinct from a valid unsafe answer.
                Queries.recordDependency(SafetyKey(Node.Type), Source, Span);
                return std::nullopt;
            }
            if (const auto Cached = Session.findFfiSafetyResult(Node.Type))
            {
                Node.Result = *Cached;
            }
            else
            {
                Node.expand(Session);
            }
            if (!Node.Result.Safe)
            {
                Failures[I] = I;
            }
            for (const auto Target : Node.Edges)
            {
                const auto Child = AddNode(Target);
                Predecessors[Child].push_back(I);
            }
        }

        solveQualification(Predecessors, Failures);
        // The graph is now final. Publish each solved non-root node through its
        // own versioned query so losing candidates cannot leak flags or values.
        // The enclosing guard reads every published answer, including back edges.
        for (std::size_t I = Nodes.size(); I-- > 0U;)
        {
            auto& Node = Nodes[I];
            if (Failures[I])
            {
                Node.Result = Nodes[*Failures[I]].Result;
            }
            std::optional<QueryGuard> Guard;
            if (I != 0U)
            {
                Guard.emplace(Queries, SafetyKey(Node.Type), Source, Span);
                if (Guard->enterResult() == QueryEnterResult::CacheHitCompleted)
                {
                    continue;
                }
                INK_RETURN_IF(Guard->enterResult() != QueryEnterResult::Entered, std::nullopt);
                for (const auto Target : Node.Edges)
                {
                    Queries.recordDependency(SafetyKey(Target), Source, Span);
                }
            }
            const auto& Value = Session.typeTable().get(Node.Type);
            if (Value.Kind == SemTypeKind::Nominal || Value.Kind == SemTypeKind::NominalInstance)
            {
                Queries.recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Node.Type), Source, Span);
                Queries.recordDependency(QueryKey::makeType(QueryKind::TypeLayoutCompute, Node.Type), Source, Span);
            }
            // A compile-time-only value or opaque pointee can terminate the graph
            // before a child safety query records the nominal facts it depends on.
            if (Node.Edges.empty() && (hir::hasTypeFlag(Value.Flags, hir::TypeFlags::IsComptimeOnly) || Value.Kind == SemTypeKind::Pointer))
            {
                for (const auto Input : Session.nominalFlagInputs(Node.Type))
                {
                    if (Input != Node.Type)
                    {
                        Queries.recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Input), Source, Span);
                    }
                }
            }
            if (Guard)
            {
                Session.storeFfiSafetyResult(Node.Type, Node.Result);
                INK_RETURN_IF(Guard->finish(QueryOutcome::Success) != QueryStatus::Completed, std::nullopt);
            }
        }
        return Nodes.front().Result;
    }

    std::optional<FfiSafetyResult> FfiValidator::queryPositionSafety(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span)
    {
        INK_RETURN_IF(!Type.valid() || Type == Session.typeTable().builtinError(), std::nullopt);
        // Contextual exceptions must not populate the type-only FFI cache.
        INK_RETURN_IF(Abi == hir::AbiKind::Ink || (IsReturnPosition && Session.typeTable().get(Type).Kind == hir::SemTypeKind::Void), FfiSafetyResult{true, FfiUnsafeReason::None, Type, Abi});
        const auto Result = queryFfiSafety(Type, Source, Span);
        INK_RETURN_IF(!Result || !Result->Safe, Result);
        if (const auto Failure = byValueFailure(Session, Type, Abi))
        {
            return Failure;
        }
        return Result;
    }

    bool FfiValidator::checkFfiSafety(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span)
    {
        const auto Result = queryPositionSafety(Type, Abi, IsReturnPosition, Source, Span);
        if (Result && !Result->Safe)
        {
            Session.diagEmitter().emitErrorDiagnostic(buildUnsafeDiagnostic(*Result, Type, Abi, Source, Span));
        }
        return Result && Result->Safe;
    }

    core::Diagnostic FfiValidator::buildUnsafeDiagnostic(const FfiSafetyResult& Result, hir::TypeId Type, hir::AbiKind Abi, core::SourceId Source, core::SourceRange Span) const
    {
        INK_RETURN_IF(Result.Reason == FfiUnsafeReason::UnsupportedFunctionAbi, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUnsupportedAbi>(Span, hir::describeAbi(Result.OffendingAbi).DisplayName).source(Source).build());
        INK_RETURN_IF(Result.Reason == FfiUnsafeReason::UnsupportedFunctionVariadic, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUnsupportedCVariadic>(Span, hir::describeAbi(Result.OffendingAbi).DisplayName).source(Source).build());
        const hir::TypeId ReportType = Result.OffendingType.valid() ? Result.OffendingType : Type;
        if (Result.Reason == FfiUnsafeReason::OverAlignedByValue)
        {
            if (const auto* Layout = Session.findComputedLayout(ReportType))
            {
                return core::makeDiagnosticBuilder<core::DiagnosticKind::SemaOverAlignedByValCAbiUnsupported>(Span, sema::formatTypeName(Session, ReportType), Layout->ByteAlign, hir::describeAbi(Result.OffendingAbi).DisplayName).source(Source).build();
            }
        }
        return core::makeDiagnosticBuilder<core::DiagnosticKind::SemaFfiUnsafeType>(Span, sema::formatTypeName(Session, ReportType), hir::describeAbi(Abi).DisplayName, describeFfiUnsafeReason(Result.Reason)).source(Source).build();
    }

    bool FfiValidator::isFfiSafe(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span)
    {
        const auto Result = queryPositionSafety(Type, Abi, IsReturnPosition, Source, Span);
        return Result && Result->Safe;
    }

    bool FfiValidator::checkExternalGlobalType(hir::TypeId Type, hir::AbiKind Abi, core::SourceId Source, core::SourceRange Span)
    {
        INK_RETURN_IF(Abi == hir::AbiKind::Ink, true);
        const auto Result = queryFfiSafety(Type, Source, Span);
        if (Result && !Result->Safe)
        {
            Session.diagEmitter().emitErrorDiagnostic(buildUnsafeDiagnostic(*Result, Type, Abi, Source, Span));
        }
        return Result && Result->Safe;
    }

    bool FfiValidator::checkFunctionConvention(const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span)
    {
        if (const auto Failure = checkFunctionAbi(Session.target(), Sig, {}))
        {
            Session.diagEmitter().emitErrorDiagnostic(buildUnsafeDiagnostic(*Failure, {}, Sig.Abi, Source, Span));
            return false;
        }
        return true;
    }

    bool FfiValidator::checkExternalFuncSignature(hir::DefId, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span)
    {
        INK_RETURN_IF(!checkFunctionConvention(Sig, Source, Span), false);
        INK_RETURN_IF(Sig.Abi == hir::AbiKind::Ink, true);

        bool Ok = true;
        for (const hir::SemFuncParam& Param : Sig.Params)
        {
            Ok &= checkFfiSafety(Param.Type, Sig.Abi, false, Source, Span);
        }
        Ok &= checkFfiSafety(Sig.ReturnType, Sig.Abi, true, Source, Span);
        INK_RETURN_IF(!Ok, false);
        const hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
        if (const auto Failure = Classifier.findUnmappedUnionTail(Sig))
        {
            const auto& Target = Session.target();
            const std::string Position = Failure->ParameterIndex ? "parameter " + std::to_string(*Failure->ParameterIndex + 1U) : "return value";
            const std::string Reason = Position + " on " + std::string(target::targetArchName(Target.arch())) + " " + std::string(target::targetOSName(Target.os())) + " uses SysV registers that omit union tail bytes. Pass the union by pointer instead";
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaFfiUnsafeType>(Source, Span, sema::formatTypeName(Session, Failure->Type), hir::describeAbi(Sig.Abi).DisplayName, Reason);
            return false;
        }
        return true;
    }
} // namespace ink::sema
