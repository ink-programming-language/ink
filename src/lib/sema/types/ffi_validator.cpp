#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <string>
#include <string_view>

namespace ink::sema
{
    namespace
    {
        std::optional<FfiSafetyResult> checkFunctionAbi(const target::TargetContext& Target, const hir::SemFuncSig& Sig, hir::TypeId Type)
        {
            const target::CallingConvention Convention = hir::toCallingConvention(Sig.Abi);
            if (!Target.supportsCallingConvention(Convention))
            {
                return FfiSafetyResult{false, FfiUnsafeReason::UnsupportedFunctionAbi, Type, Sig.Abi};
            }
            if (Sig.IsCVariadic && !Target.supportsVariadicCallingConvention(Convention))
            {
                return FfiSafetyResult{false, FfiUnsafeReason::UnsupportedFunctionVariadic, Type, Sig.Abi};
            }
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
            case FfiUnsafeReason::NotCAbiCompatible:
                return "type is not C-ABI compatible";
            }
            return "type is not C-ABI compatible";
        }
    } // namespace

    FfiValidator::FfiValidator(SemaSession& Session)
        : Session(Session)
    {
    }

    std::optional<FfiSafetyResult> FfiValidator::queryFfiSafety(hir::TypeId Type, core::SourceId Source, core::SourceRange Span)
    {
        if (!Type.valid() || Type == Session.typeTable().builtinError())
        {
            return std::nullopt;
        }

        const auto ReadCached = [&]()
        {
            return Session.findFfiSafetyResult(Type);
        };
        const auto Compute = [&]() -> QueryOutcome
        {
            if (Session.findFfiSafetyResult(Type).has_value())
            {
                return QueryOutcome::Success;
            }

            const auto Result = computeFfiSafety(Type, Source, Span);
            if (!Result)
            {
                return QueryOutcome::Failure;
            }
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
        const hir::SemType& Info = Session.typeTable().get(Type);
        const FfiSafetyResult Safe{true, FfiUnsafeReason::None, Type, hir::AbiKind::Ink};
        switch (Info.Kind)
        {
        case hir::SemTypeKind::Bool:
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::UInt:
        case hir::SemTypeKind::ISize:
        case hir::SemTypeKind::USize:
        case hir::SemTypeKind::Float32:
        case hir::SemTypeKind::Float64:
        case hir::SemTypeKind::Char:
            return Safe;
        case hir::SemTypeKind::Pointer:
            {
                const hir::SemType& Pointee = Session.typeTable().get(Info.ElementType);
                if (Pointee.Kind == hir::SemTypeKind::Reference)
                {
                    return FfiSafetyResult{false, FfiUnsafeReason::PointerToReference, Type, hir::AbiKind::Ink};
                }
                if (hir::hasTypeFlag(Pointee.Flags, hir::TypeFlags::IsOpaqueFfi))
                {
                    return Safe;
                }
                const auto Inner = queryFfiSafety(Info.ElementType, Source, Span);
                if (!Inner || !Inner->Safe)
                {
                    return Inner;
                }
                return Safe;
            }
        case hir::SemTypeKind::Function:
            {
                if (Info.FuncSig == nullptr || Info.FuncSig->Spelling != frontend::ast::FuncTypeSpelling::Func || Info.FuncSig->Abi == hir::AbiKind::Ink)
                {
                    return FfiSafetyResult{false, FfiUnsafeReason::InkFunctionOrFuncPtr, Type, hir::AbiKind::Ink};
                }
                const hir::SemFuncSig& Sig = *Info.FuncSig;
                if (const auto Failure = checkFunctionAbi(Session.target(), Sig, Type))
                {
                    return Failure;
                }
                for (const hir::SemFuncParam& Param : Sig.Params)
                {
                    const auto Result = queryFfiSafety(Param.Type, Source, Span);
                    if (!Result || !Result->Safe)
                    {
                        return Result;
                    }
                }
                const auto Result = queryPositionSafety(Sig.ReturnType, Sig.Abi, true, Source, Span);
                if (!Result || !Result->Safe)
                {
                    return Result;
                }
                return FfiSafetyResult{true, FfiUnsafeReason::None, Type, Sig.Abi};
            }
        case hir::SemTypeKind::String:
            return FfiSafetyResult{false, FfiUnsafeReason::StringOwnedRaii, Type, hir::AbiKind::Ink};
        case hir::SemTypeKind::Reference:
            return FfiSafetyResult{false, FfiUnsafeReason::ReferenceNotPermitted, Type, hir::AbiKind::Ink};
        default:
            return FfiSafetyResult{false, FfiUnsafeReason::NotCAbiCompatible, Type, hir::AbiKind::Ink};
        }
    }

    std::optional<FfiSafetyResult> FfiValidator::queryPositionSafety(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span)
    {
        if (!Type.valid() || Type == Session.typeTable().builtinError())
        {
            return std::nullopt;
        }
        // Contextual exceptions must not populate the type-only FFI cache.
        if (Abi == hir::AbiKind::Ink || (IsReturnPosition && Session.typeTable().get(Type).Kind == hir::SemTypeKind::Void))
        {
            return FfiSafetyResult{true, FfiUnsafeReason::None, Type, Abi};
        }
        return queryFfiSafety(Type, Source, Span);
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
        if (Result.Reason == FfiUnsafeReason::UnsupportedFunctionAbi)
        {
            return core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUnsupportedAbi>(Span, hir::describeAbi(Result.OffendingAbi).DisplayName).source(Source).build();
        }
        if (Result.Reason == FfiUnsafeReason::UnsupportedFunctionVariadic)
        {
            return core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUnsupportedCVariadic>(Span, hir::describeAbi(Result.OffendingAbi).DisplayName).source(Source).build();
        }
        const hir::TypeId ReportType = Result.OffendingType.valid() ? Result.OffendingType : Type;
        return core::makeDiagnosticBuilder<core::DiagnosticKind::SemaFfiUnsafeType>(Span, sema::formatTypeName(Session, ReportType), hir::describeAbi(Abi).DisplayName, describeFfiUnsafeReason(Result.Reason)).source(Source).build();
    }

    bool FfiValidator::isFfiSafe(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span)
    {
        const auto Result = queryPositionSafety(Type, Abi, IsReturnPosition, Source, Span);
        return Result && Result->Safe;
    }

    bool FfiValidator::checkExternalFuncSignature(hir::DefId, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span)
    {
        if (const auto Failure = checkFunctionAbi(Session.target(), Sig, {}))
        {
            Session.diagEmitter().emitErrorDiagnostic(buildUnsafeDiagnostic(*Failure, {}, Sig.Abi, Source, Span));
            return false;
        }
        if (Sig.Abi == hir::AbiKind::Ink)
        {
            return true;
        }

        bool Ok = true;
        for (const hir::SemFuncParam& Param : Sig.Params)
        {
            Ok &= checkFfiSafety(Param.Type, Sig.Abi, false, Source, Span);
        }
        Ok &= checkFfiSafety(Sig.ReturnType, Sig.Abi, true, Source, Span);
        return Ok;
    }
} // namespace ink::sema
