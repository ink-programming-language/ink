#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <string>

namespace ink::sema
{
    FfiValidator::FfiValidator(SemaSession& Session)
        : Session(Session)
    {
    }

    bool FfiValidator::checkFfiSafety(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span)
    {
        return checkFfiSafetyImpl(Type, Abi, IsReturnPosition, Source, Span, true);
    }

    bool FfiValidator::isFfiSafe(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span)
    {
        return checkFfiSafetyImpl(Type, Abi, IsReturnPosition, Source, Span, false);
    }

    bool FfiValidator::checkFfiSafetyImpl(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span, bool EmitDiag)
    {
        if (!Type.valid() || Type == Session.typeTable().builtinError())
        {
            return false;
        }

        if (Abi == hir::AbiKind::Ink)
        {
            return true;
        }

        const hir::SemType& Info = Session.typeTable().get(Type);
        if (IsReturnPosition && Info.Kind == hir::SemTypeKind::Void)
        {
            return true;
        }

        QueryGuard Guard(Session.queryEngine(), QueryKey::makeType(QueryKind::FfiSafetyCheck, Type), Source, Span);
        if (Guard.enterResult() != QueryEnterResult::Entered && Guard.enterResult() != QueryEnterResult::CacheHitCompleted)
        {
            return false;
        }
        if (const std::optional<bool> Cached = Session.findFfiSafety(Type); Cached.has_value())
        {
            if (Guard.enterResult() == QueryEnterResult::Entered && Guard.finish(QueryOutcome::Success) != QueryStatus::Completed)
            {
                return false;
            }
            if (!*Cached && EmitDiag)
            {
                const std::string TypeName = sema::formatTypeName(Session, Type);
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaFfiUnsafeType>(Source, Span, {}, TypeName, std::string(hir::describeAbi(Abi).DisplayName), "type is not C-ABI compatible"));
            }
            return *Cached;
        }
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return false;
        }

        bool Safe = false;
        bool ChildEmittedDiag = false;
        std::string Reason = "type is not C-ABI compatible";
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
            Safe = true;
            break;
        case hir::SemTypeKind::Pointer:
            {
                const hir::SemType& Pointee = Session.typeTable().get(Info.ElementType);
                if (Pointee.Kind == hir::SemTypeKind::Reference)
                {
                    Safe = false;
                    Reason = "pointer to reference is not FFI-safe";
                }
                else if (hir::hasTypeFlag(Pointee.Flags, hir::TypeFlags::IsOpaqueFfi))
                {
                    Safe = true;
                }
                else
                {
                    Safe = checkFfiSafetyImpl(Info.ElementType, Abi, false, Source, Span, EmitDiag);
                    if (!Safe && EmitDiag)
                    {
                        ChildEmittedDiag = true;
                    }
                }
                break;
            }
        case hir::SemTypeKind::Function:
            if (Info.FuncSig != nullptr && Info.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::Func && Info.FuncSig->Abi != hir::AbiKind::Ink)
            {
                Safe = true;
            }
            else
            {
                Safe = false;
                Reason = "Ink function values and func_ptr are not C-ABI compatible";
            }
            break;
        case hir::SemTypeKind::String:
            Safe = false;
            Reason = "'string' is an Ink-owned RAII type and not FFI-safe";
            break;
        case hir::SemTypeKind::Reference:
            Safe = false;
            Reason = "references are not permitted in non-Ink ABI signatures; use pointers";
            break;
        default:
            Safe = false;
            break;
        }

        if (Guard.finish(QueryOutcome::Success) != QueryStatus::Completed)
        {
            return false;
        }
        Session.storeFfiSafety(Type, Safe);
        if (!Safe && EmitDiag && !ChildEmittedDiag)
        {
            const std::string TypeName = sema::formatTypeName(Session, Type);
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaFfiUnsafeType>(Source, Span, {}, TypeName, std::string(hir::describeAbi(Abi).DisplayName), Reason));
        }
        return Safe;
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

    bool FfiValidator::checkExternalSymbolName(std::string_view SymbolName, core::SourceId Source, core::SourceRange Span) const
    {
        if (SymbolName.empty() || SymbolName.find('\0') != std::string_view::npos)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidExternalSymbolName>(Source, Span, {}, std::string(SymbolName)));
            return false;
        }
        return true;
    }

    bool FfiValidator::validatePostSignatureContext(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const DeclAttrSummary& Summary)
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDecl);
        if (Header == nullptr)
        {
            return true;
        }

        bool Ok = true;
        const std::string DeclNameStr = Header->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Header->Name)) : std::string("<decl>");

        if (Header->Kind == SemDeclKind::Function)
        {
            const SemFunctionDetail* Fn = Session.findFunctionDetail(TargetDecl, InstanceKey);
            if (Fn == nullptr)
            {
                return true;
            }

            if (Summary.IsLinkImport)
            {
                if (Fn->HasBody || Header->IsTemplate || Header->IsComptime)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "#[linkImport] function must be bodyless, non-generic, and non-comptime"));
                    Ok = false;
                }
            }
            if (Summary.IsLinkExport)
            {
                if (!Fn->HasBody || Header->IsTemplate || Header->IsComptime || Fn->Signature.CanonicalSig.IsCVariadic)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "#[linkExport] function must have a body, be non-generic, non-comptime, and non-variadic"));
                    Ok = false;
                }
            }
            if (!Fn->HasBody && !Summary.IsLinkImport)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "bodyless top-level function declaration requires #[linkImport]"));
                Ok = false;
            }
            if ((Summary.InlineHint != hir::InlineHintKind::None || Summary.IsCold) && (!Fn->HasBody || Header->IsComptime))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, Summary.IsCold ? "cold" : "inline", "requires a non-comptime function with a body"));
                Ok = false;
            }
            if (Summary.HasExplicitAbi)
            {
                if (Header->IsComptime)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "abi", "#[abi] cannot be used on comptime functions"));
                    Ok = false;
                }
                else
                {
                    if (!checkExternalFuncSignature(TargetDecl, Fn->Signature.CanonicalSig, Header->Origin.Source, Header->Origin.Span))
                    {
                        Ok = false;
                    }
                }
            }
            else if (Fn->Signature.CanonicalSig.IsCVariadic)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedCVariadic>(Header->Origin.Source, Header->Origin.Span, {}, "Ink"));
                Ok = false;
            }
            if (Summary.IsNoReturn && Fn->Signature.CanonicalSig.ReturnType != Session.typeTable().builtinVoid())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "noreturn", "#[noreturn] function must return 'void'"));
                Ok = false;
            }
            if (Summary.IsInitHook)
            {
                if (!Fn->HasBody || Header->IsTemplate || Header->IsComptime || !Fn->Signature.Params.empty() || Fn->Signature.CanonicalSig.ReturnType != Session.typeTable().builtinVoid() || Fn->Signature.CanonicalSig.IsCVariadic)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "init", "#[init] hook must be a non-generic, non-comptime body function with signature 'func() -> void'"));
                    Ok = false;
                }
            }
            if (Summary.IsUnitTest)
            {
                if (!Fn->HasBody || Header->IsTemplate || Header->IsComptime || !Fn->Signature.Params.empty() || Fn->Signature.CanonicalSig.ReturnType != Session.typeTable().builtinVoid() || Fn->Signature.CanonicalSig.IsCVariadic)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "test", "#[test] function must be a non-generic, non-comptime body function with signature 'func() -> void'"));
                    Ok = false;
                }
            }
        }
        else if (Header->Kind == SemDeclKind::GlobalVar)
        {
            const SemVarDetail* Var = Session.findVarDetail(TargetDecl, InstanceKey);
            if (Var == nullptr)
            {
                return true;
            }
            if (Summary.HasExplicitAbi)
            {
                if (!Summary.IsLinkImport && !Summary.IsLinkExport)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "abi", "#[abi] on global variable requires #[linkImport] or #[linkExport]"));
                    Ok = false;
                }
                else if (Summary.ExplicitAbi != hir::AbiKind::C)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "abi", "global variable #[abi] only accepts \"C\""));
                    Ok = false;
                }
                else if (Var->Type.valid())
                {
                    if (!checkFfiSafety(Var->Type, hir::AbiKind::C, false, Header->Origin.Source, Header->Origin.Span))
                    {
                        Ok = false;
                    }
                }
            }
            if (Summary.IsLinkImport && Var->HasInitializer)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "#[linkImport] global variable must not have an initializer"));
                Ok = false;
            }
            if (Summary.IsLinkExport && Header->IsComptime)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "#[linkExport] cannot be used on 'comptime const'"));
                Ok = false;
            }
            if (Summary.IsGlobalAllocator && (!Var->IsConst || Summary.IsLinkImport || Header->IsComptime))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidGlobalAllocator>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "#[globalAllocator] must be a non-imported runtime 'const' top-level variable"));
                Ok = false;
            }
        }

        return Ok;
    }
} // namespace ink::sema
