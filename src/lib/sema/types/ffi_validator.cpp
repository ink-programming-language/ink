#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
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

        return runQuery(
            Session.queryEngine(), QueryKey::makeType(QueryKind::FfiSafetyCheck, Type), Source, Span,
            [&]()
            {
                return Session.findFfiSafetyResult(Type);
            },
            [&]() -> QueryOutcome
            {
                if (Session.findFfiSafetyResult(Type).has_value())
                {
                    return QueryOutcome::Success;
                }

                const hir::SemType& Info = Session.typeTable().get(Type);
                FfiSafetyResult Result{false, FfiUnsafeReason::NotCAbiCompatible, Type, hir::AbiKind::Ink};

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
                    Result = FfiSafetyResult{true, FfiUnsafeReason::None, Type, hir::AbiKind::Ink};
                    break;
                case hir::SemTypeKind::Pointer:
                    {
                        const hir::SemType& Pointee = Session.typeTable().get(Info.ElementType);
                        if (Pointee.Kind == hir::SemTypeKind::Reference)
                        {
                            Result = FfiSafetyResult{false, FfiUnsafeReason::PointerToReference, Type, hir::AbiKind::Ink};
                        }
                        else if (hir::hasTypeFlag(Pointee.Flags, hir::TypeFlags::IsOpaqueFfi))
                        {
                            Result = FfiSafetyResult{true, FfiUnsafeReason::None, Type, hir::AbiKind::Ink};
                        }
                        else
                        {
                            const auto Inner = queryFfiSafety(Info.ElementType, Source, Span);
                            if (!Inner)
                            {
                                return QueryOutcome::Failure;
                            }
                            Result = Inner->Safe ? FfiSafetyResult{true, FfiUnsafeReason::None, Type, hir::AbiKind::Ink} : *Inner;
                        }
                        break;
                    }
                case hir::SemTypeKind::Function:
                    if (Info.FuncSig == nullptr || Info.FuncSig->Spelling != frontend::ast::FuncTypeSpelling::Func || Info.FuncSig->Abi == hir::AbiKind::Ink)
                    {
                        Result = FfiSafetyResult{false, FfiUnsafeReason::InkFunctionOrFuncPtr, Type, hir::AbiKind::Ink};
                    }
                    else
                    {
                        const hir::SemFuncSig& FnSig = *Info.FuncSig;
                        const target::TargetContext& Target = Session.target();
                        const target::CallingConvention Cc = hir::toCallingConvention(FnSig.Abi);
                        if (!Target.supportsCallingConvention(Cc))
                        {
                            Result = FfiSafetyResult{false, FfiUnsafeReason::UnsupportedFunctionAbi, Type, FnSig.Abi};
                        }
                        else if (FnSig.IsCVariadic && !Target.supportsVariadicCallingConvention(Cc))
                        {
                            Result = FfiSafetyResult{false, FfiUnsafeReason::UnsupportedFunctionVariadic, Type, FnSig.Abi};
                        }
                        else
                        {
                            Result = FfiSafetyResult{true, FfiUnsafeReason::None, Type, FnSig.Abi};
                            for (const hir::SemFuncParam& Param : FnSig.Params)
                            {
                                const auto ParamRes = queryFfiSafety(Param.Type, Source, Span);
                                if (!ParamRes)
                                {
                                    return QueryOutcome::Failure;
                                }
                                if (!ParamRes->Safe)
                                {
                                    Result = *ParamRes;
                                    break;
                                }
                            }
                            if (Result.Safe)
                            {
                                const hir::SemType& RetInfo = Session.typeTable().get(FnSig.ReturnType);
                                if (RetInfo.Kind != hir::SemTypeKind::Void)
                                {
                                    const auto RetRes = queryFfiSafety(FnSig.ReturnType, Source, Span);
                                    if (!RetRes)
                                    {
                                        return QueryOutcome::Failure;
                                    }
                                    if (!RetRes->Safe)
                                    {
                                        Result = *RetRes;
                                    }
                                }
                            }
                        }
                    }
                    break;
                case hir::SemTypeKind::String:
                    Result = FfiSafetyResult{false, FfiUnsafeReason::StringOwnedRaii, Type, hir::AbiKind::Ink};
                    break;
                case hir::SemTypeKind::Reference:
                    Result = FfiSafetyResult{false, FfiUnsafeReason::ReferenceNotPermitted, Type, hir::AbiKind::Ink};
                    break;
                default:
                    Result = FfiSafetyResult{false, FfiUnsafeReason::NotCAbiCompatible, Type, hir::AbiKind::Ink};
                    break;
                }

                Session.storeFfiSafetyResult(Type, Result);
                return QueryOutcome::Success;
            },
            []() -> std::optional<FfiSafetyResult>
            {
                return std::nullopt;
            });
    }

    bool FfiValidator::checkFfiSafety(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span)
    {
        if (!Type.valid() || Type == Session.typeTable().builtinError())
        {
            return false;
        }
        if (Abi == hir::AbiKind::Ink)
        {
            return true;
        }
        if (IsReturnPosition && Session.typeTable().get(Type).Kind == hir::SemTypeKind::Void)
        {
            return true;
        }

        const auto Res = queryFfiSafety(Type, Source, Span);
        if (!Res)
        {
            return false;
        }
        if (Res->Safe)
        {
            return true;
        }
        if (Res->Reason == FfiUnsafeReason::UnsupportedFunctionAbi)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedAbi>(Source, Span, {}, std::string(hir::describeAbi(Res->OffendingAbi).DisplayName)));
            return false;
        }
        if (Res->Reason == FfiUnsafeReason::UnsupportedFunctionVariadic)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedCVariadic>(Source, Span, {}, std::string(hir::describeAbi(Res->OffendingAbi).DisplayName)));
            return false;
        }
        const hir::TypeId ReportType = Res->OffendingType.valid() ? Res->OffendingType : Type;
        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaFfiUnsafeType>(Source, Span, {}, sema::formatTypeName(Session, ReportType), std::string(hir::describeAbi(Abi).DisplayName), std::string(describeFfiUnsafeReason(Res->Reason))));
        return false;
    }

    bool FfiValidator::isFfiSafe(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span)
    {
        if (!Type.valid() || Type == Session.typeTable().builtinError())
        {
            return false;
        }
        if (Abi == hir::AbiKind::Ink)
        {
            return true;
        }
        if (IsReturnPosition && Session.typeTable().get(Type).Kind == hir::SemTypeKind::Void)
        {
            return true;
        }
        const auto Res = queryFfiSafety(Type, Source, Span);
        return Res.has_value() && Res->Safe;
    }

    bool FfiValidator::checkExternalFuncSignature(hir::DefId FuncDef, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span)
    {
        static_cast<void>(FuncDef);
        const target::TargetContext& Target = Session.target();
        const target::CallingConvention Cc = hir::toCallingConvention(Sig.Abi);
        if (!Target.supportsCallingConvention(Cc))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedAbi>(Source, Span, {}, std::string(hir::describeAbi(Sig.Abi).DisplayName)));
            return false;
        }

        if (Sig.IsCVariadic)
        {
            if (!Target.supportsVariadicCallingConvention(Cc))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedCVariadic>(Source, Span, {}, std::string(hir::describeAbi(Sig.Abi).DisplayName)));
                return false;
            }
        }

        if (Sig.Abi == hir::AbiKind::Ink)
        {
            return true;
        }

        bool Ok = true;
        for (const hir::SemFuncParam& Param : Sig.Params)
        {
            if (!checkFfiSafety(Param.Type, Sig.Abi, false, Source, Span))
            {
                Ok = false;
            }
        }
        if (!checkFfiSafety(Sig.ReturnType, Sig.Abi, true, Source, Span))
        {
            Ok = false;
        }
        return Ok;
    }
} // namespace ink::sema
