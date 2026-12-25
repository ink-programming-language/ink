#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "scalar_constant_folder.h"

#include <algorithm>
#include <string>
#include <utility>

namespace ink::sema
{
    namespace
    {
        bool isOrderingOp(frontend::ast::BinaryOpKind Op) noexcept
        {
            return Op == frontend::ast::BinaryOpKind::Less || Op == frontend::ast::BinaryOpKind::LessEqual || Op == frontend::ast::BinaryOpKind::Greater || Op == frontend::ast::BinaryOpKind::GreaterEqual;
        }

        bool supportsComparison(const hir::SemType& Type, bool Ordering) noexcept
        {
            if (hir::isNumericScalarType(Type) || Type.Kind == hir::SemTypeKind::Char || Type.Kind == hir::SemTypeKind::Pointer)
            {
                return true;
            }
            return !Ordering && (Type.Kind == hir::SemTypeKind::Bool || (Type.Kind == hir::SemTypeKind::Function && Type.FuncSig && hir::isSingleSlotFunction(*Type.FuncSig)));
        }
    } // namespace

    CheckedExprResult TypeChecker::checkExpr(const frontend::ast::Expr* Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        if (Expr == nullptr)
        {
            return Err;
        }

        if (Active->ConstantMode == ConstantExprMode::AttributeArgument)
        {
            // Attributes run before signature resolution. Only literal arithmetic
            // and concatenation are independent of names, overloads and type queries.
            switch (Expr->getKind())
            {
            case frontend::ast::ExprKind::IntegerLiteral:
            case frontend::ast::ExprKind::StringLiteral:
            case frontend::ast::ExprKind::Paren:
                break;
            case frontend::ast::ExprKind::Unary:
                {
                    const auto Op = frontend::ast::cast<frontend::ast::UnaryExpr>(Expr)->Op;
                    if (Op != frontend::ast::UnaryOpKind::Plus && Op != frontend::ast::UnaryOpKind::Minus && Op != frontend::ast::UnaryOpKind::BitNot)
                    {
                        return Err;
                    }
                    break;
                }
            case frontend::ast::ExprKind::Binary:
                {
                    const auto Domain = binaryOpDomain(frontend::ast::cast<frontend::ast::BinaryExpr>(Expr)->Op);
                    if (Domain != BinaryOpDomain::Arithmetic && Domain != BinaryOpDomain::Bitwise && Domain != BinaryOpDomain::Shift)
                    {
                        return Err;
                    }
                    break;
                }
            default:
                return Err;
            }
        }
        switch (Expr->getKind())
        {
        case frontend::ast::ExprKind::Error:
            return Err;

        case frontend::ast::ExprKind::IntegerLiteral:
            {
                const auto* Lit = frontend::ast::cast<frontend::ast::IntegerLiteralExpr>(Expr);
                const auto Val = NumEval.parseIntegerLiteral(Lit->RawText, Lit->Base, Active->Source, Expr->getSourceRange());
                if (!Val.has_value())
                {
                    return Err;
                }
                CheckedExprResult Out;
                Out.Type = Session.typeTable().builtinComptimeInt();
                Out.Payload = *Val;
                return Out;
            }

        case frontend::ast::ExprKind::FloatLiteral:
            {
                const auto* Lit = frontend::ast::cast<frontend::ast::FloatLiteralExpr>(Expr);
                const auto Val = NumEval.parseFloatLiteral(Lit->RawText, Active->Source, Expr->getSourceRange());
                if (!Val.has_value())
                {
                    return Err;
                }
                CheckedExprResult Out;
                Out.Type = Session.typeTable().builtinComptimeFloat();
                Out.Payload = *Val;
                return Out;
            }

        case frontend::ast::ExprKind::BoolLiteral:
            {
                const auto* Lit = frontend::ast::cast<frontend::ast::BoolLiteralExpr>(Expr);
                const hir::TypeId BoolTy = Session.typeTable().builtinBool();
                const hir::ConstValId ValId = Session.constValPool().intern(ComptimeValue::makeBool(BoolTy, Lit->Value));
                CheckedExprResult Out;
                Out.Type = BoolTy;
                Out.ConstValue = ValId;
                Out.Payload = Active->Builder->buildConstVal(ValId, BoolTy, hir::PlaceCategory::Rvalue, Expr->getSourceRange());
                return Out;
            }

        case frontend::ast::ExprKind::CharLiteral:
            {
                const auto* Lit = frontend::ast::cast<frontend::ast::CharLiteralExpr>(Expr);
                const hir::TypeId CharTy = Session.typeTable().builtinChar();
                const hir::ConstValId ValId = Session.constValPool().intern(ComptimeValue::makeChar(CharTy, Lit->Value));
                CheckedExprResult Out;
                Out.Type = CharTy;
                Out.ConstValue = ValId;
                Out.Payload = Active->Builder->buildConstVal(ValId, CharTy, hir::PlaceCategory::Rvalue, Expr->getSourceRange());
                return Out;
            }

        case frontend::ast::ExprKind::StringLiteral:
            {
                const auto* Lit = frontend::ast::cast<frontend::ast::StringLiteralExpr>(Expr);
                if (!Session.wellKnownItems().isBound(WellKnownItemKind::StringType))
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Active->Source, Expr->getSourceRange(), {}, "std.builtin.string"));
                    return Err;
                }
                const hir::TypeId StrTy = Session.typeTable().builtinString();
                const hir::ConstValId ValId = Session.constValPool().intern(ComptimeValue::makeString(StrTy, std::string(Lit->Decoded)));
                CheckedExprResult Out;
                Out.Type = StrTy;
                Out.ConstValue = ValId;
                Out.Payload = Active->Builder->buildConstVal(ValId, StrTy, hir::PlaceCategory::Rvalue, Expr->getSourceRange());
                return Out;
            }

        case frontend::ast::ExprKind::NullptrLiteral:
            {
                CheckedExprResult Out;
                Out.Type = Session.typeTable().builtinUntypedNullptr();
                Out.Payload = CheckedExprResult::NullLiteral{};
                return Out;
            }

        case frontend::ast::ExprKind::Paren:
            return checkExpr(frontend::ast::cast<frontend::ast::ParenExpr>(Expr)->Inner, CurrentScope, ExpectedType, Use);

        case frontend::ast::ExprKind::Identifier:
            return checkIdentifierExpr(*frontend::ast::cast<frontend::ast::IdentifierExpr>(Expr), CurrentScope, Use);

        case frontend::ast::ExprKind::MemberAccess:
            return checkMemberAccessExpr(*frontend::ast::cast<frontend::ast::MemberAccessExpr>(Expr), CurrentScope, Use);

        case frontend::ast::ExprKind::Unary:
            return checkUnaryExpr(*frontend::ast::cast<frontend::ast::UnaryExpr>(Expr), CurrentScope, ExpectedType);

        case frontend::ast::ExprKind::Binary:
            return checkBinaryExpr(*frontend::ast::cast<frontend::ast::BinaryExpr>(Expr), CurrentScope, ExpectedType, Use);

        case frontend::ast::ExprKind::Call:
            return checkCallExpr(*frontend::ast::cast<frontend::ast::CallExpr>(Expr), CurrentScope);

        case frontend::ast::ExprKind::If:
            return checkIfExpr(*frontend::ast::cast<frontend::ast::IfExpr>(Expr), CurrentScope, ExpectedType, Use);

        case frontend::ast::ExprKind::Comptime:
            {
                const auto* Inner = frontend::ast::cast<frontend::ast::ComptimeExpr>(Expr)->Inner;
                const bool CrossingToRuntime = !Active->IsComptimeOnly;
                CheckedExprResult Result;
                {
                    const ScopedComptimeMode ComptimeGuard(Active->IsComptimeOnly, true);
                    Result = checkExpr(Inner, CurrentScope, ExpectedType);
                }
                if (Result.isError() || Result.untyped() || Result.isNullPtr())
                {
                    return Result;
                }
                if (!requireConstant(Result, Inner->getSourceRange(), "non-constant expression"))
                {
                    return Err;
                }
                const auto Type = Result.Type;
                const auto Value = CrossingToRuntime ? canonicalizeFloatForRuntime(Session, *Result.ConstValue) : *Result.ConstValue;
                return applyConversion(std::move(Result), Type, Value, Expr->getSourceRange());
            }

        default:
            unsupportedSyntax(Expr->getSourceRange(), frontend::ast::exprKindName(Expr->getKind()));
            return Err;
        }
    }

    CheckedExprResult TypeChecker::checkIdentifierExpr(const frontend::ast::IdentifierExpr& Expr, ScopeId CurrentScope, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        const std::uint32_t UseOrder = Session.nameResolver().scope(CurrentScope).CurrentOrder;
        const auto Lookup = Session.nameResolver().lookupUnqualified(CurrentScope, Expr.Name, {}, UseOrder);
        if (!Lookup.has_value())
        {
            Session.recordModuleLoadFailure(Lookup.error());
            return Err;
        }

        const std::string NameStr(core::NamePool::instance().text(Expr.Name));
        if (Lookup->Kind == LookupOutcomeKind::ForbiddenInitHookRef)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInitHookDirectReferenceForbidden>(Active->Source, Expr.getSourceRange(), {}, NameStr));
            return Err;
        }
        if (Lookup->Kind == LookupOutcomeKind::BlockedOuterLocalCapture)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBlockedOuterLocalCapture>(Active->Source, Expr.getSourceRange(), {}, "local function or closure", NameStr, "outer runtime variable cannot be captured implicitly"));
            return Err;
        }
        if (Lookup->Kind != LookupOutcomeKind::Decls || Lookup->Decls.empty())
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Active->Source, Expr.getSourceRange(), {}, NameStr));
            return Err;
        }

        // Check if this refers to a function or overload set.
        const SemDeclHeader* FirstHdr = Session.findLoadedDeclHeader(Lookup->Decls.front());
        if (FirstHdr == nullptr)
        {
            return Err;
        }

        if (FirstHdr->Kind == SemDeclKind::Function || FirstHdr->Kind == SemDeclKind::GlobalVar)
        {
            return checkResolvedReference(*FirstHdr, Lookup->Decls, Expr.getSourceRange(), Use);
        }

        if (const auto Local = Active->ComptimeLocals.find(FirstHdr->Def); Local != Active->ComptimeLocals.end())
        {
            if (!Local->second.Value)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUseOfUninitializedVar>(Active->Source, Expr.getSourceRange(), {}, NameStr));
                return Err;
            }
            const hir::ConstValId EffectiveVal = Active->IsComptimeOnly ? *Local->second.Value : canonicalizeFloatForRuntime(Session, *Local->second.Value);
            CheckedExprResult Out;
            Out.ConstValue = EffectiveVal;
            Out.Type = Session.constValPool().get(EffectiveVal).Type;
            Out.Payload = Active->Builder->buildConstVal(EffectiveVal, Out.Type, hir::PlaceCategory::Rvalue, Expr.getSourceRange());
            return Out;
        }

        // Check local variable / param slot.
        if (const auto SlotIt = Active->LocalSlotsByDef.find(FirstHdr->Def); SlotIt != Active->LocalSlotsByDef.end())
        {
            const SemVarDetail* Var = Session.findVarDetail(FirstHdr->Def);
            const hir::TypeId VarTy = Var != nullptr ? Var->Type : Session.typeTable().builtinError();
            if (!VarTy.valid() || VarTy == Session.typeTable().builtinError())
            {
                return Err;
            }
            const hir::SemType& VarTypeInfo = Session.typeTable().get(VarTy);
            if (VarTypeInfo.Kind == hir::SemTypeKind::Reference)
            {
                const hir::HirExpr* SlotRef = Active->Builder->buildSlotRef(SlotIt->second, VarTy, hir::PlaceCategory::ConstPlace, Expr.getSourceRange());
                const hir::PlaceCategory DerefCat = VarTypeInfo.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                CheckedExprResult Out;
                Out.Type = VarTypeInfo.ElementType;
                Out.Category = DerefCat;
                Out.Payload = Active->Builder->buildDeref(SlotRef, VarTypeInfo.ElementType, DerefCat, Expr.getSourceRange());
                return Out;
            }
            CheckedExprResult Out;
            Out.Type = VarTy;
            Out.Category = (Var != nullptr && Var->IsMutable) ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace;
            Out.Payload = Active->Builder->buildSlotRef(SlotIt->second, VarTy, Out.Category, Expr.getSourceRange());
            return Out;
        }

        if (Active->IsComptimeOnly && (FirstHdr->Kind == SemDeclKind::LocalVar || FirstHdr->Kind == SemDeclKind::Param))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Active->Source, Expr.getSourceRange(), {}, NameStr));
            return Err;
        }
        if (FirstHdr->Kind != SemDeclKind::LocalVar)
        {
            unsupportedSyntax(Expr.getSourceRange(), "declaration in value position");
        }
        return Err;
    }

    CheckedExprResult TypeChecker::checkResolvedReference(const SemDeclHeader& Header, std::span<const hir::DefId> Decls, core::SourceRange Span, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        CheckedExprResult Out;
        if (Header.Kind == SemDeclKind::Function)
        {
            if (Header.DecodedAttrs != nullptr && Header.DecodedAttrs->IsInitHook)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInitHookDirectReferenceForbidden>(Active->Source, Span, {}, std::string(core::NamePool::instance().text(Header.Name))));
                return Err;
            }
            if (Use == ExprUse::Callee)
            {
                Out.Payload = CheckedExprResult::OverloadSet(Decls.begin(), Decls.end());
                return Out;
            }
            if (Decls.size() != 1U)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaAmbiguousOverload>(Active->Source, Span, {}, std::string(core::NamePool::instance().text(Header.Name))));
                return Err;
            }
            if (Header.IsComptime)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeFuncCalledInRuntime>(Active->Source, Span, {}, std::string(core::NamePool::instance().text(Header.Name))));
                return Err;
            }
            const auto* Fn = Session.readFunctionSignature(Header.Def, Active->Source, Span);
            if (Fn == nullptr)
            {
                unsupportedSyntax(Span, "reference to an unresolved function signature");
                return Err;
            }
            hir::SemFuncSig Sig = Fn->Signature.CanonicalSig;
            Sig.Spelling = frontend::ast::FuncTypeSpelling::Func;
            Out.Type = Session.typeTable().internFunc(Sig);
            Out.Payload = Active->Builder->buildFuncRef(Header.Def, nullptr, Out.Type, Span);
            Out.ConstValue = Session.constValPool().intern(ComptimeValue::makeFuncSym(Out.Type, Header.Def, nullptr));
            return Out;
        }
        if (Header.IsComptime)
        {
            Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::ComptimeConstEval, Header.Def), Active->Source, Span);
            if (!Session.findComptimeConstVal(Header.Def, nullptr))
            {
                static_cast<void>(evalComptimeConstDecl(Header.Def));
            }
            if (const auto Value = Session.findComptimeConstVal(Header.Def, nullptr))
            {
                const hir::ConstValId EffectiveVal = Active->IsComptimeOnly ? *Value : canonicalizeFloatForRuntime(Session, *Value);
                Out.Type = Session.constValPool().get(EffectiveVal).Type;
                Out.ConstValue = EffectiveVal;
                Out.Payload = Active->Builder->buildConstVal(EffectiveVal, Out.Type, hir::PlaceCategory::Rvalue, Span);
                return Out;
            }
            return Err;
        }
        if (Active->IsComptimeOnly && Use != ExprUse::AddressOf)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Active->Source, Span, {}, std::string(core::NamePool::instance().text(Header.Name))));
            return Err;
        }
        Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::GlobalDeclType, Header.Def), Active->Source, Span);
        const auto* Var = Session.findVarDetail(Header.Def);
        if (Var != nullptr && !Var->Type.valid() && Var->TypeSyntax == nullptr && Var->DefaultExprAst != nullptr)
        {
            hir::HirGlobalVar IgnoredVar;
            const hir::HirFuncBody* IgnoredDyn = nullptr;
            if (!checkGlobalVarInit(Header.Def, IgnoredVar, IgnoredDyn))
            {
                return Err;
            }
            Var = Session.findVarDetail(Header.Def);
        }
        if (Var == nullptr || !Var->Type.valid())
        {
            unsupportedSyntax(Span, "reference to an unresolved global type");
            return Err;
        }
        if (Var->Type == Err.Type)
        {
            return Err;
        }
        Out.Type = Var->Type;
        Out.Category = Var->IsMutable ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace;
        Out.Payload = Active->Builder->buildGlobalRef(Header.Def, nullptr, Out.Type, Out.Category, Span);
        return Out;
    }

    CheckedExprResult TypeChecker::checkMemberAccessExpr(const frontend::ast::MemberAccessExpr& Expr, ScopeId CurrentScope, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        // Module-qualified symbol access: mod.sym or a.b.sym.
        std::vector<core::Name> PathSegs;
        const frontend::ast::Expr* Cursor = &Expr;
        while (Cursor != nullptr)
        {
            if (Cursor->getKind() == frontend::ast::ExprKind::MemberAccess)
            {
                const auto* Mem = frontend::ast::cast<frontend::ast::MemberAccessExpr>(Cursor);
                if (!Mem->Member.isIdentifier())
                {
                    return Err;
                }
                PathSegs.push_back(Mem->Member.identifier());
                Cursor = Mem->Base;
            }
            else if (Cursor->getKind() == frontend::ast::ExprKind::Identifier)
            {
                PathSegs.push_back(frontend::ast::cast<frontend::ast::IdentifierExpr>(Cursor)->Name);
                Cursor = nullptr;
            }
            else
            {
                PathSegs.clear();
                break;
            }
        }

        if (PathSegs.size() >= 2U)
        {
            std::reverse(PathSegs.begin(), PathSegs.end());
            const std::uint32_t UseOrder = Session.nameResolver().scope(CurrentScope).CurrentOrder;
            const auto Qual = Session.nameResolver().resolveQualifiedPath(CurrentScope, PathSegs, {}, UseOrder, Active->Source, Expr.getSourceRange());
            if (!Qual.has_value())
            {
                Session.recordModuleLoadFailure(Qual.error());
                return Err;
            }
            if (Qual->WasInitHook)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInitHookDirectReferenceForbidden>(Active->Source, Expr.getSourceRange(), {}, std::string(core::NamePool::instance().text(PathSegs.back()))));
                return Err;
            }
            if (Qual->Kind == LookupOutcomeKind::AmbiguousModuleAndSymbol)
            {
                const std::size_t AmbigIdx = std::min(Qual->FailedSegmentIndex, PathSegs.size() - 1U);
                const ModuleInterface* TMod = Qual->TargetModule.has_value() ? Session.getModule(*Qual->TargetModule) : nullptr;
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaImportAmbiguousModuleOrSymbol>(Active->Source, Expr.getSourceRange(), {}, std::string(core::NamePool::instance().text(PathSegs[AmbigIdx])), TMod != nullptr ? std::string(TMod->canonicalPath()) : std::string{}));
                return Err;
            }
            if (Qual->WasPrivate)
            {
                const ModuleInterface* TMod = Qual->TargetModule.has_value() ? Session.getModule(*Qual->TargetModule) : nullptr;
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaPrivateAccessViolation>(Active->Source, Expr.getSourceRange(), {}, std::string(core::NamePool::instance().text(PathSegs.back())), TMod != nullptr ? std::string(TMod->canonicalPath()) : std::string{}));
                return Err;
            }
            if (Qual->Kind == LookupOutcomeKind::Decls && !Qual->Decls.empty())
            {
                const SemDeclHeader* FirstHdr = Session.findLoadedDeclHeader(Qual->Decls.front());
                if (FirstHdr != nullptr && (FirstHdr->Kind == SemDeclKind::Function || FirstHdr->Kind == SemDeclKind::GlobalVar))
                {
                    return checkResolvedReference(*FirstHdr, Qual->Decls, Expr.getSourceRange(), Use);
                }
            }
            if (Qual->RootWasModuleNamespace)
            {
                const std::size_t MissingIdx = std::min(Qual->FailedSegmentIndex, PathSegs.size() - 1U);
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Active->Source, Expr.getSourceRange(), {}, std::string(core::NamePool::instance().text(PathSegs[MissingIdx]))));
                return Err;
            }
        }

        // Scalar/pointer member access error in Phase 1.
        CheckedExprResult Base = checkExpr(Expr.Base, CurrentScope, std::nullopt);
        if (!Base.isError())
        {
            const std::string MemName = Expr.Member.isIdentifier() ? std::string(core::NamePool::instance().text(Expr.Member.identifier())) : std::string("<member>");
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaMemberNotFound>(Active->Source, Expr.getSourceRange(), {}, sema::formatTypeName(Session, Base.Type), MemName));
        }
        return Err;
    }

    CheckedExprResult TypeChecker::buildAddressOfResult(CheckedExprResult Place, core::SourceRange Span, std::string_view RvalueMessage)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        if (Place.isError())
        {
            return Err;
        }
        if (Place.Category == hir::PlaceCategory::Rvalue || Place.expression() == nullptr)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Span, {}, std::string(RvalueMessage)));
            return Err;
        }
        const bool IsConstPtr = Place.Category == hir::PlaceCategory::ConstPlace;
        const hir::TypeId PtrTy = Session.typeTable().internPointer(Place.Type, IsConstPtr ? hir::Qualifier::Const : hir::Qualifier::Mut);
        CheckedExprResult Out;
        Out.Type = PtrTy;
        Out.Payload = Active->Builder->buildAddressOf(Place.expression(), PtrTy, Span);
        if (Place.expression()->kind() == hir::HirExprKind::GlobalRef)
        {
            const auto* GRef = hir::cast<hir::HirGlobalRefExpr>(Place.expression());
            Out.ConstValue = Session.constValPool().intern(ComptimeValue::makeGlobalAddr(PtrTy, GRef->GlobalDef, GRef->HostInstance));
        }
        return Out;
    }

    CheckedExprResult TypeChecker::checkUnaryExpr(const frontend::ast::UnaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        if ((Expr.Op == frontend::ast::UnaryOpKind::Plus || Expr.Op == frontend::ast::UnaryOpKind::Minus) && Expr.Operand != nullptr && Expr.Operand->getKind() == frontend::ast::ExprKind::Unary)
        {
            // Both operands belong to this source AST. Compare original byte offsets, not token order.
            const auto* Inner = frontend::ast::cast<frontend::ast::UnaryExpr>(Expr.Operand);
            if (Active->Source.valid() && Inner->Op == Expr.Op && Expr.OpSpan.isValid() && Inner->OpSpan.isValid() && Expr.OpSpan.getEnd() == Inner->OpSpan.getBegin())
            {
                const bool Plus = Expr.Op == frontend::ast::UnaryOpKind::Plus;
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaAdjacentPrefixSigns>(Active->Source, Expr.getSourceRange(), {}, Plus ? "+" : "-", Plus ? "+= 1" : "-= 1"));
                return Err;
            }
        }

        if (Expr.Op == frontend::ast::UnaryOpKind::AddressOf)
        {
            return buildAddressOfResult(checkExpr(Expr.Operand, CurrentScope, std::nullopt, ExprUse::AddressOf), Expr.getSourceRange(), "cannot take address of an rvalue");
        }

        if (Expr.Op == frontend::ast::UnaryOpKind::Deref)
        {
            CheckedExprResult Ptr = checkExpr(Expr.Operand, CurrentScope, std::nullopt);
            if (Ptr.isError())
            {
                return Err;
            }
            if (Ptr.untyped() != nullptr)
            {
                Ptr = landUntypedToDefault(std::move(Ptr), Expr.Operand != nullptr ? Expr.Operand->getSourceRange() : Expr.getSourceRange());
                if (Ptr.isError())
                {
                    return Err;
                }
            }
            const hir::SemType& Info = Session.typeTable().get(Ptr.Type);
            if (Ptr.expression() == nullptr || Info.Kind != hir::SemTypeKind::Pointer)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Active->Source, Expr.getSourceRange(), {}, sema::formatTypeName(Session, Ptr.Type), "dereferenced"));
                return Err;
            }
            const hir::PlaceCategory DerefCat = Info.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
            CheckedExprResult Out;
            Out.Type = Info.ElementType;
            Out.Category = DerefCat;
            Out.Payload = Active->Builder->buildDeref(Ptr.expression(), Info.ElementType, DerefCat, Expr.getSourceRange());
            return Out;
        }

        // Unary +, -, ~, ! do NOT forward ExpectedType downward when operand is runtime, but untyped propagates cleanly!
        CheckedExprResult Operand = checkExpr(Expr.Operand, CurrentScope, std::nullopt);
        if (Operand.isError())
        {
            return Err;
        }

        if (Expr.Op == frontend::ast::UnaryOpKind::LogicalNot)
        {
            if (Operand.Type != Session.typeTable().builtinBool())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "!", "operand must be 'bool'"));
                return Err;
            }
            CheckedExprResult Out;
            Out.Type = Session.typeTable().builtinBool();
            Out.Trap = Operand.Trap;
            if (Operand.ConstValue.has_value())
            {
                const bool Val = !Session.constValPool().get(*Operand.ConstValue).boolValue();
                const hir::ConstValId Folded = Session.constValPool().intern(ComptimeValue::makeBool(Out.Type, Val));
                Out.ConstValue = Folded;
                Out.Payload = Active->Builder->buildConstVal(Folded, Out.Type, hir::PlaceCategory::Rvalue, Expr.getSourceRange());
            }
            else
            {
                Out.Payload = Active->Builder->buildUnaryArith(hir::HirUnaryOpKind::LogicalNot, Operand.expression(), Out.Type, Expr.getSourceRange());
            }
            return Out;
        }

        if (Expr.Op == frontend::ast::UnaryOpKind::BitNot && !Operand.isUntypedInt() && !hir::isIntegerType(Session.typeTable().get(Operand.Type)))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "~", "operand must be an integer"));
            return Err;
        }

        if (Operand.untyped() != nullptr)
        {
            const auto Res = NumEval.evalUnary(Expr.Op, *Operand.untyped(), Active->Source, Expr.getSourceRange());
            if (!Res.has_value())
            {
                return Err;
            }
            CheckedExprResult Out;
            Out.Type = Res->Kind == UntypedNumericKind::Int ? Session.typeTable().builtinComptimeInt() : Session.typeTable().builtinComptimeFloat();
            Out.Payload = *Res;
            return Out;
        }

        const hir::SemType& Info = Session.typeTable().get(Operand.Type);
        hir::HirUnaryOpKind HirOp = hir::HirUnaryOpKind::Plus;
        if (Expr.Op == frontend::ast::UnaryOpKind::Plus)
        {
            if (!hir::isNumericScalarType(Info))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "+", "operand must be numeric"));
                return Err;
            }
            HirOp = hir::HirUnaryOpKind::Plus;
        }
        else if (Expr.Op == frontend::ast::UnaryOpKind::Minus)
        {
            if (!hir::isSignedIntegerType(Info) && !hir::isFloatType(Info))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "-", "unary '-' requires a signed integer or float"));
                return Err;
            }
            HirOp = hir::HirUnaryOpKind::Negate;
        }
        else if (Expr.Op == frontend::ast::UnaryOpKind::BitNot)
        {
            HirOp = hir::HirUnaryOpKind::BitNot;
        }
        else
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "unary op", "unsupported unary operator"));
            return Err;
        }

        CheckedExprResult Out;
        Out.Type = Operand.Type;
        Out.Trap = Operand.Trap;
        Out.Payload = Active->Builder->buildUnaryArith(HirOp, Operand.expression(), Out.Type, Expr.getSourceRange());
        if (Operand.ConstValue.has_value())
        {
            Out.ConstValue = tryFoldUnaryConst(Session, HirOp, Out.Type, *Operand.ConstValue);
        }
        static_cast<void>(ExpectedType);
        return Out;
    }

    bool TypeChecker::checkArithmeticOperand(frontend::ast::BinaryOpKind Op, hir::TypeId Type, core::SourceRange OpSpan)
    {
        const hir::SemType& TyInfo = Session.typeTable().get(Type);
        if (binaryOpDomain(Op) == BinaryOpDomain::Bitwise || Op == frontend::ast::BinaryOpKind::Mod)
        {
            if (!hir::isIntegerType(TyInfo))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, {}, "integer op", "operator requires integer operands"));
                return false;
            }
        }
        else if (!hir::isNumericScalarType(TyInfo))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, {}, "arithmetic op", "operator requires numeric operands"));
            return false;
        }
        return true;
    }

    bool TypeChecker::checkShiftOperands(hir::TypeId LhsType, CheckedExprResult& Rhs, core::SourceRange OpSpan, core::SourceRange RhsSpan)
    {
        const hir::SemType& LhsInfo = Session.typeTable().get(LhsType);
        if (!hir::isIntegerType(LhsInfo))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, {}, "<< / >>", "left operand must be an integer"));
            return false;
        }
        if (Rhs.IsDivergent)
        {
            return true;
        }
        if (Rhs.isUntypedInt())
        {
            Rhs = landUntypedToDefault(std::move(Rhs), RhsSpan);
        }
        if (Rhs.isError())
        {
            return false;
        }
        if (!Rhs.Type.valid() || !hir::isIntegerType(Session.typeTable().get(Rhs.Type)))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, {}, "<< / >>", "shift count must be an integer"));
            return false;
        }
        if (Rhs.ConstValue.has_value())
        {
            const auto& Count = Session.constValPool().get(*Rhs.ConstValue);
            if (Count.Kind == ComptimeValueKind::SignedInt && Count.intValue().isNegative())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaNegativeShift>(Active->Source, RhsSpan, {}, Count.intValue().toDecimalString(true), sema::formatTypeName(Session, LhsType)));
                return false;
            }
            const std::uint32_t Width = hir::integerBitWidth(LhsInfo, Session.target());
            if (const auto U64 = Count.intValue().tryGetUInt64(); U64.has_value() && *U64 >= Width)
            {
                static_cast<void>(Session.diagEmitter().emitWarning<core::DiagnosticKind::SemaWarnShiftOutOfRange>(Active->Source, RhsSpan, {}, std::to_string(*U64), sema::formatTypeName(Session, LhsType)));
            }
        }
        return Rhs.expression() != nullptr;
    }

    CheckedExprResult TypeChecker::buildShift(const frontend::ast::BinaryExpr& Expr, CheckedExprResult Lhs, CheckedExprResult Rhs)
    {
        if (Lhs.isError() || !Lhs.expression() || !checkShiftOperands(Lhs.Type, Rhs, Expr.OpSpan, Expr.Right->getSourceRange()))
        {
            return CheckedExprResult::error(Session.typeTable().builtinError());
        }
        CheckedExprResult Out;
        Out.Type = Lhs.Type;
        Out.Payload = Active->Builder->buildBinaryArith(mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Lhs.Type, Expr.getSourceRange());
        foldBinaryConst(Session, Expr.Op, Lhs, Rhs, Expr.OpSpan, Out);
        return Out;
    }

    CheckedExprResult TypeChecker::checkBinaryExpr(const frontend::ast::BinaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        const auto Domain = binaryOpDomain(Expr.Op);
        if (Domain == BinaryOpDomain::Unsupported)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, std::string(frontend::ast::binaryOpKindName(Expr.Op)), "unsupported operand domain"));
            return Err;
        }
        if (Domain == BinaryOpDomain::Logical)
        {
            const hir::TypeId BoolTy = Session.typeTable().builtinBool();
            CheckedExprResult Lhs = checkExpr(Expr.Left, CurrentScope, BoolTy);
            Lhs = finalizeUntypedOrConvert(std::move(Lhs), BoolTy, Expr.Left->getSourceRange());
            CheckedExprResult Rhs = checkExpr(Expr.Right, CurrentScope, BoolTy);
            Rhs = finalizeUntypedOrConvert(std::move(Rhs), BoolTy, Expr.Right->getSourceRange());
            if (Lhs.isError() || Rhs.isError() || Lhs.expression() == nullptr || Rhs.expression() == nullptr)
            {
                return Err;
            }
            CheckedExprResult Out;
            Out.Type = BoolTy;
            Out.Payload = Active->Builder->buildShortCircuitLogical(Expr.Op == frontend::ast::BinaryOpKind::LogicalOr, Lhs.expression(), Rhs.expression(), Expr.getSourceRange());
            Out.Trap = Lhs.Trap;
            if (Lhs.ConstValue)
            {
                const bool LV = Session.constValPool().get(*Lhs.ConstValue).boolValue();
                const bool ShortCircuit = LV == (Expr.Op == frontend::ast::BinaryOpKind::LogicalOr);
                Out.ConstValue = ShortCircuit ? Lhs.ConstValue : Rhs.ConstValue;
                if (!ShortCircuit)
                {
                    Out.Trap = Rhs.Trap;
                }
            }
            return Out;
        }

        CheckedExprResult Lhs = checkExpr(Expr.Left, CurrentScope, std::nullopt);
        CheckedExprResult Rhs = checkExpr(Expr.Right, CurrentScope, std::nullopt);
        if (Lhs.isError() || Rhs.isError())
        {
            return Err;
        }

        if (Expr.Op == frontend::ast::BinaryOpKind::Add && Lhs.Type == Session.typeTable().builtinString() && Lhs.Type == Rhs.Type && Lhs.ConstValue && Rhs.ConstValue)
        {
            auto& Pool = Session.constValPool();
            const auto Value = Pool.intern(ComptimeValue::makeString(Lhs.Type, Pool.get(*Lhs.ConstValue).stringValue() + Pool.get(*Rhs.ConstValue).stringValue()));
            CheckedExprResult Out;
            Out.Type = Lhs.Type;
            Out.ConstValue = Value;
            Out.Payload = Active->Builder->buildConstVal(Value, Out.Type, hir::PlaceCategory::Rvalue, Expr.getSourceRange());
            return Out;
        }
        if (Active->ConstantMode == ConstantExprMode::AttributeArgument && (!Lhs.isUntypedInt() || !Rhs.isUntypedInt()))
        {
            return Err;
        }

        // Pure untyped numeric binary arithmetic & comparisons (256-bit exact comptime_int!).
        const bool LhsUntyped = Lhs.untyped() != nullptr;
        const bool RhsUntyped = Rhs.untyped() != nullptr;
        if (LhsUntyped && RhsUntyped)
        {
            if (Lhs.untyped()->Kind != Rhs.untyped()->Kind)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, Expr.getSourceRange(), {}, sema::formatTypeName(Session, Lhs.Type), sema::formatTypeName(Session, Rhs.Type)));
                return Err;
            }
            if (Domain == BinaryOpDomain::Comparison)
            {
                const auto Cmp = NumEval.evalComparison(Expr.Op, *Lhs.untyped(), *Rhs.untyped(), Active->Source, Expr.getSourceRange());
                if (!Cmp.has_value())
                {
                    return Err;
                }
                const hir::TypeId BoolTy = Session.typeTable().builtinBool();
                const hir::ConstValId ValId = Session.constValPool().intern(ComptimeValue::makeBool(BoolTy, *Cmp));
                CheckedExprResult Out;
                Out.Type = BoolTy;
                Out.ConstValue = ValId;
                Out.Payload = Active->Builder->buildConstVal(ValId, BoolTy, hir::PlaceCategory::Rvalue, Expr.getSourceRange());
                return Out;
            }
            if ((Lhs.isUntypedFloat() || Rhs.isUntypedFloat()) && (Expr.Op == frontend::ast::BinaryOpKind::Mod || Domain == BinaryOpDomain::Bitwise || Domain == BinaryOpDomain::Shift))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "float op", "operator is not supported for floating-point operands"));
                return Err;
            }
            const auto Folded = NumEval.evalBinary(Expr.Op, *Lhs.untyped(), *Rhs.untyped(), Active->Source, Expr.getSourceRange());
            if (!Folded.has_value())
            {
                return Err;
            }
            CheckedExprResult Out;
            Out.Type = Folded->Kind == UntypedNumericKind::Int ? Session.typeTable().builtinComptimeInt() : Session.typeTable().builtinComptimeFloat();
            Out.Payload = *Folded;
            return Out;
        }

        // An untyped null literal has no ordering. Converting it to the other
        // operand's type first would make it indistinguishable from a typed pointer.
        if ((Lhs.isNullPtr() || Rhs.isNullPtr()) && (Domain != BinaryOpDomain::Comparison || isOrderingOp(Expr.Op) || LhsUntyped || RhsUntyped))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, std::string(frontend::ast::binaryOpKindName(Expr.Op)), "nullptr requires equality comparison with a typed pointer"));
            return Err;
        }

        // Shift operations with at least one concrete side.
        if (Domain == BinaryOpDomain::Shift)
        {
            if (LhsUntyped && !RhsUntyped)
            {
                if (Use == ExprUse::Argument && !ExpectedType && Lhs.isUntypedInt() && hir::isIntegerType(Session.typeTable().get(Rhs.Type)))
                {
                    CheckedExprResult Deferred;
                    Deferred.Type = NumEval.defaultConcreteTypeFor(UntypedNumericKind::Int);
                    Deferred.Payload = std::make_shared<ShiftArgument>(&Expr, std::move(Lhs), std::move(Rhs));
                    return Deferred;
                }
                const std::optional<hir::TypeId> ShiftExpected = (ExpectedType.has_value() && hir::isIntegerType(Session.typeTable().get(*ExpectedType))) ? ExpectedType : std::nullopt;
                Lhs = finalizeUntypedOrConvert(std::move(Lhs), ShiftExpected, Expr.Left->getSourceRange());
            }
            return buildShift(Expr, std::move(Lhs), std::move(Rhs));
        }

        // Harmonize untyped / nullptr operand with the concrete operand.
        if ((LhsUntyped || Lhs.isNullPtr()) && !RhsUntyped && !Rhs.isNullPtr())
        {
            Lhs = finalizeUntypedOrConvert(std::move(Lhs), Rhs.Type, Expr.Left->getSourceRange());
        }
        else if ((RhsUntyped || Rhs.isNullPtr()) && !LhsUntyped && !Lhs.isNullPtr())
        {
            Rhs = finalizeUntypedOrConvert(std::move(Rhs), Lhs.Type, Expr.Right->getSourceRange());
        }
        else if (Lhs.isNullPtr() && Rhs.isNullPtr())
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Active->Source, Expr.getSourceRange(), {}));
            return Err;
        }

        if (Lhs.isError() || Rhs.isError() || Lhs.expression() == nullptr || Rhs.expression() == nullptr)
        {
            return Err;
        }

        // Handle pointer equality/comparison with *T vs *const T.
        if (Domain == BinaryOpDomain::Comparison && Lhs.Type != Rhs.Type)
        {
            const hir::SemType& LI = Session.typeTable().get(Lhs.Type);
            const hir::SemType& RI = Session.typeTable().get(Rhs.Type);
            if (LI.Kind == hir::SemTypeKind::Pointer && RI.Kind == hir::SemTypeKind::Pointer && LI.ElementType == RI.ElementType)
            {
                const auto ConstPtr = LI.IsConstQual ? Lhs.Type : Rhs.Type;
                Lhs = finalizeUntypedOrConvert(std::move(Lhs), ConstPtr, Expr.Left->getSourceRange());
                Rhs = finalizeUntypedOrConvert(std::move(Rhs), ConstPtr, Expr.Right->getSourceRange());
                if (Lhs.isError() || Rhs.isError())
                {
                    return Err;
                }
            }
        }

        if (Lhs.Type != Rhs.Type)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, Expr.getSourceRange(), {}, sema::formatTypeName(Session, Lhs.Type), sema::formatTypeName(Session, Rhs.Type)));
            return Err;
        }

        const hir::SemType& TyInfo = Session.typeTable().get(Lhs.Type);
        if (Domain == BinaryOpDomain::Comparison)
        {
            if (!supportsComparison(TyInfo, isOrderingOp(Expr.Op)))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "comparison", "operands cannot be compared"));
                return Err;
            }
            CheckedExprResult Out;
            Out.Type = Session.typeTable().builtinBool();
            Out.Payload = Active->Builder->buildBinaryArith(mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Out.Type, Expr.getSourceRange());
            foldBinaryConst(Session, Expr.Op, Lhs, Rhs, Expr.OpSpan, Out);
            return Out;
        }

        if (!checkArithmeticOperand(Expr.Op, Lhs.Type, Expr.OpSpan))
        {
            return Err;
        }

        CheckedExprResult Out;
        Out.Type = Lhs.Type;
        Out.Payload = Active->Builder->buildBinaryArith(mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Out.Type, Expr.getSourceRange());
        foldBinaryConst(Session, Expr.Op, Lhs, Rhs, Expr.OpSpan, Out);
        return Out;
    }

    CheckedExprResult TypeChecker::checkIfExpr(const frontend::ast::IfExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        const hir::TypeId BoolTy = Session.typeTable().builtinBool();

        if (Expr.IsComptime)
        {
            auto EvalComptimeCond = [&](const frontend::ast::Expr* CondExpr) -> std::optional<bool>
            {
                CheckedExprResult Cond = checkExpr(CondExpr, CurrentScope, BoolTy);
                Cond = finalizeUntypedOrConvert(std::move(Cond), BoolTy, CondExpr->getSourceRange());
                if (Cond.isError() || Cond.expression() == nullptr)
                {
                    return std::nullopt;
                }
                if (!requireConstant(Cond, CondExpr->getSourceRange(), "non-constant condition"))
                {
                    return std::nullopt;
                }
                return Session.constValPool().get(*Cond.ConstValue).boolValue();
            };

            const auto FirstCond = EvalComptimeCond(Expr.Condition);
            if (!FirstCond.has_value())
            {
                return Err;
            }
            if (*FirstCond)
            {
                return checkExpr(Expr.ThenExpr, CurrentScope, ExpectedType, Use);
            }
            for (const auto& Elif : Expr.ElifBranches)
            {
                const auto NextCond = EvalComptimeCond(Elif.Condition);
                if (!NextCond.has_value())
                {
                    return Err;
                }
                if (*NextCond)
                {
                    return checkExpr(Elif.ThenExpr, CurrentScope, ExpectedType, Use);
                }
            }
            return checkExpr(Expr.ElseExpr, CurrentScope, ExpectedType, Use);
        }

        if (Use == ExprUse::Callee)
        {
            Use = ExprUse::Value;
        }

        struct FlattenedCond
        {
                const hir::HirExpr* HirCond = nullptr;
                std::optional<bool> ConstBool;
                std::optional<ConstantTrap> Trap;
                core::SourceRange Span;
        };

        std::vector<FlattenedCond> Conds;
        std::vector<CheckedExprResult> Arms;
        std::vector<core::SourceRange> ArmSpans;
        Conds.reserve(1U + Expr.ElifBranches.size());
        Arms.reserve(2U + Expr.ElifBranches.size());
        ArmSpans.reserve(2U + Expr.ElifBranches.size());

        auto CheckCond = [&](const frontend::ast::Expr* CondExpr, core::SourceRange BranchSpan) -> bool
        {
            CheckedExprResult Cond = checkExpr(CondExpr, CurrentScope, BoolTy);
            Cond = finalizeUntypedOrConvert(std::move(Cond), BoolTy, CondExpr->getSourceRange());
            if (Cond.isError() || Cond.expression() == nullptr)
            {
                return false;
            }
            std::optional<bool> ConstBool;
            if (Cond.ConstValue.has_value())
            {
                ConstBool = Session.constValPool().get(*Cond.ConstValue).boolValue();
            }
            Conds.push_back(FlattenedCond{Cond.expression(), ConstBool, Cond.Trap, BranchSpan});
            return true;
        };

        if (!CheckCond(Expr.Condition, Expr.getSourceRange()))
        {
            return Err;
        }
        Arms.push_back(checkExpr(Expr.ThenExpr, CurrentScope, ExpectedType, Use));
        ArmSpans.push_back(Expr.ThenExpr->getSourceRange());

        for (const auto& Elif : Expr.ElifBranches)
        {
            if (!CheckCond(Elif.Condition, Elif.Span))
            {
                return Err;
            }
            Arms.push_back(checkExpr(Elif.ThenExpr, CurrentScope, ExpectedType, Use));
            ArmSpans.push_back(Elif.ThenExpr->getSourceRange());
        }

        Arms.push_back(checkExpr(Expr.ElseExpr, CurrentScope, ExpectedType, Use));
        ArmSpans.push_back(Expr.ElseExpr->getSourceRange());

        for (const auto& Arm : Arms)
        {
            if (Arm.isError())
            {
                return Err;
            }
        }

        const CheckedExprResult* FirstNonDiv = nullptr;
        bool SelectsPlace = false;
        bool AllMutablePlace = true;
        bool AllDivergent = true;
        bool AllContextual = true;
        const auto IsContextual = [](const CheckedExprResult& Arm)
        {
            return Arm.untyped() || Arm.isNullPtr() || Arm.conditional() || Arm.shift() || Arm.IsDivergent;
        };
        for (const auto& Arm : Arms)
        {
            AllContextual &= IsContextual(Arm);
            if (Arm.IsDivergent)
            {
                continue;
            }
            AllDivergent = false;
            if (FirstNonDiv == nullptr)
            {
                FirstNonDiv = &Arm;
                SelectsPlace = Arm.Category != hir::PlaceCategory::Rvalue;
                AllMutablePlace = Arm.Category == hir::PlaceCategory::MutablePlace;
            }
            else
            {
                if (Arm.Category == hir::PlaceCategory::Rvalue || Arm.Type != FirstNonDiv->Type)
                {
                    SelectsPlace = false;
                }
                if (Arm.Category != hir::PlaceCategory::MutablePlace)
                {
                    AllMutablePlace = false;
                }
            }
        }

        const bool Defer = Use == ExprUse::Argument && !ExpectedType && AllContextual && !AllDivergent;
        const auto Unified = SelectsPlace ? FirstNonDiv->Type : (ExpectedType ? *ExpectedType : unifyBranchArmTypes(Arms, Expr.getSourceRange(), Defer));
        if (!Unified.valid() || Unified == Session.typeTable().builtinError())
        {
            return Err;
        }

        if (Defer)
        {
            CheckedExprResult Acc = std::move(Arms.back());
            core::SourceRange AccSpan = ArmSpans.back();
            for (std::size_t K = Conds.size(); K > 0U; --K)
            {
                const std::size_t Idx = K - 1U;
                CheckedExprResult Deferred;
                Deferred.Type = Unified;
                Deferred.Payload = std::make_shared<ConditionalArgument>(Conds[Idx].HirCond, std::move(Arms[Idx]), std::move(Acc), ArmSpans[Idx], AccSpan, Conds[Idx].Span);
                Acc = std::move(Deferred);
                AccSpan = Conds[Idx].Span;
            }
            return Acc;
        }

        for (std::size_t I = 0U; I < Arms.size(); ++I)
        {
            Arms[I] = finalizeUntypedOrConvert(std::move(Arms[I]), Unified, ArmSpans[I]);
            if (Arms[I].isError() || Arms[I].expression() == nullptr)
            {
                return Err;
            }
        }

        const hir::PlaceCategory OutCategory = SelectsPlace ? (AllMutablePlace ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace) : hir::PlaceCategory::Rvalue;
        CheckedExprResult Acc = std::move(Arms.back());
        for (std::size_t K = Conds.size(); K > 0U; --K)
        {
            const std::size_t Idx = K - 1U;
            CheckedExprResult Combined;
            Combined.Type = Unified;
            Combined.IsDivergent = Arms[Idx].IsDivergent && Acc.IsDivergent;
            Combined.Category = OutCategory;
            Combined.Trap = Conds[Idx].Trap;
            if (Conds[Idx].ConstBool.has_value())
            {
                const auto& Selected = *Conds[Idx].ConstBool ? Arms[Idx] : Acc;
                Combined.ConstValue = Selected.ConstValue;
                Combined.Trap = Selected.Trap;
            }
            Combined.Payload = Active->Builder->buildConditional(Conds[Idx].HirCond, Arms[Idx].expression(), Acc.expression(), Unified, OutCategory, false, Conds[Idx].Span);
            Acc = std::move(Combined);
        }
        return Acc;
    }

    hir::TypeId TypeChecker::unifyBranchArmTypes(std::span<const CheckedExprResult> Arms, core::SourceRange Span, bool AllowDeferredNull)
    {
        bool AllDivergent = true;
        std::optional<hir::TypeId> ConcreteType;
        std::optional<hir::TypeId> ConditionalType;
        bool HasUntypedInt = false;
        bool HasUntypedFloat = false;
        bool HasNullPtr = false;

        for (const CheckedExprResult& Arm : Arms)
        {
            if (Arm.IsDivergent)
            {
                continue;
            }
            AllDivergent = false;
            if (Arm.isUntypedInt())
            {
                HasUntypedInt = true;
            }
            else if (Arm.isUntypedFloat())
            {
                HasUntypedFloat = true;
            }
            else if (Arm.Type == Session.typeTable().builtinUntypedNullptr())
            {
                HasNullPtr = true;
            }
            else if (Arm.conditional() || Arm.shift())
            {
                if (!ConditionalType.has_value())
                {
                    ConditionalType = Arm.Type;
                }
                else if (*ConditionalType != Arm.Type)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Active->Source, Span, {}, sema::formatTypeName(Session, *ConditionalType), sema::formatTypeName(Session, Arm.Type), "conditional expression"));
                    return Session.typeTable().builtinError();
                }
            }
            else
            {
                if (!ConcreteType.has_value())
                {
                    ConcreteType = Arm.Type;
                }
                else if (*ConcreteType != Arm.Type)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Active->Source, Span, {}, sema::formatTypeName(Session, *ConcreteType), sema::formatTypeName(Session, Arm.Type), "conditional expression"));
                    return Session.typeTable().builtinError();
                }
            }
        }

        if (AllDivergent)
        {
            return Arms.front().Type;
        }
        const hir::TypeId NullTy = Session.typeTable().builtinUntypedNullptr();
        if (ConcreteType.has_value())
        {
            if (ConditionalType.has_value() && *ConditionalType != *ConcreteType && *ConditionalType != NullTy)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Active->Source, Span, {}, sema::formatTypeName(Session, *ConditionalType), sema::formatTypeName(Session, *ConcreteType), "conditional expression"));
                return Session.typeTable().builtinError();
            }
            return *ConcreteType;
        }
        if (ConditionalType.has_value())
        {
            if (*ConditionalType == NullTy)
            {
                if (!HasUntypedInt && !HasUntypedFloat)
                {
                    if (AllowDeferredNull)
                    {
                        return NullTy;
                    }
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Active->Source, Span, {}));
                    return Session.typeTable().builtinError();
                }
            }
            else
            {
                const hir::SemType& CondInfo = Session.typeTable().get(*ConditionalType);
                const bool IntCompat = !HasUntypedInt || hir::isIntegerType(CondInfo);
                const bool FloatCompat = !HasUntypedFloat || hir::isFloatType(CondInfo);
                const bool NullCompat = !HasNullPtr || CondInfo.Kind == hir::SemTypeKind::Pointer || (CondInfo.Kind == hir::SemTypeKind::Function && CondInfo.FuncSig != nullptr && hir::isSingleSlotFunction(*CondInfo.FuncSig));
                if (IntCompat && FloatCompat && NullCompat)
                {
                    return *ConditionalType;
                }
            }
        }
        if (HasNullPtr && !HasUntypedInt && !HasUntypedFloat && !ConditionalType.has_value())
        {
            if (AllowDeferredNull)
            {
                return NullTy;
            }
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Active->Source, Span, {}));
            return Session.typeTable().builtinError();
        }
        if (HasUntypedInt && !HasUntypedFloat && !HasNullPtr && !ConditionalType.has_value())
        {
            return NumEval.defaultConcreteTypeFor(UntypedNumericKind::Int);
        }
        if (HasUntypedFloat && !HasUntypedInt && !HasNullPtr && !ConditionalType.has_value())
        {
            return NumEval.defaultConcreteTypeFor(UntypedNumericKind::Float);
        }

        const hir::TypeId FirstTy = ConditionalType.value_or(HasUntypedInt ? Session.typeTable().builtinComptimeInt() : (HasUntypedFloat ? Session.typeTable().builtinComptimeFloat() : NullTy));
        const hir::TypeId SecondTy = HasUntypedInt && FirstTy != Session.typeTable().builtinComptimeInt() ? Session.typeTable().builtinComptimeInt() : (HasUntypedFloat && FirstTy != Session.typeTable().builtinComptimeFloat() ? Session.typeTable().builtinComptimeFloat() : NullTy);
        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Active->Source, Span, {}, sema::formatTypeName(Session, FirstTy), sema::formatTypeName(Session, SecondTy), "conditional expression"));
        return Session.typeTable().builtinError();
    }

    CheckedExprResult TypeChecker::landUntypedToDefault(CheckedExprResult Value, core::SourceRange Span, bool EmitDiag)
    {
        if (Value.isError() || Value.IsDivergent)
        {
            return Value;
        }
        if (Value.isNullPtr())
        {
            if (EmitDiag)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Active->Source, Span, {}));
            }
            return CheckedExprResult::error(Session.typeTable().builtinError());
        }
        if (Value.untyped() != nullptr)
        {
            const auto Narrowed = NumEval.narrowUntypedToConcrete(*Value.untyped(), std::nullopt, Active->Source, Span, EmitDiag);
            if (!Narrowed.has_value())
            {
                return CheckedExprResult::error(Session.typeTable().builtinError());
            }
            const auto Type = NumEval.defaultConcreteTypeFor(Value.untyped()->Kind);
            return applyConversion(std::move(Value), Type, *Narrowed, Span);
        }
        if (Value.isFuncName())
        {
            const hir::SemType& Info = Session.typeTable().get(Value.Type);
            if (Info.Kind == hir::SemTypeKind::Function && Info.FuncSig != nullptr && Info.FuncSig->Abi == hir::AbiKind::Ink && Info.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::Func)
            {
                const hir::TypeId Target = Value.Type;
                return applyConversion(std::move(Value), Target, hir::HirCastKind::FuncNameToFuncValue, Span);
            }
        }
        return Value;
    }

    CheckedExprResult TypeChecker::applyConversion(CheckedExprResult Value, hir::TypeId Target, const ConversionAction& Action, core::SourceRange Span)
    {
        const hir::TypeId SrcType = Value.Type;
        const std::optional<hir::ConstValId> SrcConst = Value.ConstValue;
        Value.Type = Target;
        if (std::holds_alternative<IdentityConversion>(Action))
        {
            if (Value.isFuncName() && SrcType != Target)
            {
                const auto* FRef = hir::cast<hir::HirFuncRefExpr>(Value.expression());
                Value.Payload = Active->Builder->buildFuncRef(FRef->FuncDef, FRef->InstanceKey, Target, Span);
                Value.ConstValue = Session.constValPool().intern(ComptimeValue::makeFuncSym(Target, FRef->FuncDef, FRef->InstanceKey));
            }
            return Value;
        }
        Value.Category = hir::PlaceCategory::Rvalue;
        Value.ConstValue.reset();
        if (const auto* Constant = std::get_if<hir::ConstValId>(&Action))
        {
            Value.ConstValue = *Constant;
            Value.Payload = Active->Builder->buildConstVal(*Constant, Target, Value.Category, Span);
        }
        else if (const auto* ShiftPlan = std::get_if<ShiftConversion>(&Action))
        {
            const auto& Shift = *Value.shift();
            auto Left = applyConversion(Shift.Left, Target, ShiftPlan->LeftValue, Shift.Expr->Left->getSourceRange());
            return buildShift(*Shift.Expr, std::move(Left), Shift.Count);
        }
        else if (const auto* Cast = std::get_if<hir::HirCastKind>(&Action))
        {
            Value.Payload = Active->Builder->buildCast(*Cast, Value.expression(), Target, Span);
            if (SrcConst.has_value())
            {
                Value.ConstValue = tryFoldScalarCast(Session, *Cast, SrcType, Target, *SrcConst);
            }
        }
        else
        {
            const auto& Plan = *std::get<std::shared_ptr<const ConditionalConversion>>(Action);
            const auto& Branch = *Value.conditional();
            const auto Then = applyConversion(Branch.ThenValue, Target, Plan.ThenAction, Branch.ThenSpan);
            const auto Else = applyConversion(Branch.ElseValue, Target, Plan.ElseAction, Branch.ElseSpan);
            if (Then.isError() || Else.isError())
            {
                return CheckedExprResult::error(Session.typeTable().builtinError());
            }
            Value.Payload = Active->Builder->buildConditional(Branch.Condition, Then.expression(), Else.expression(), Target, Value.Category, false, Branch.Span);
        }
        return Value;
    }

    CheckedExprResult TypeChecker::finalizeUntypedOrConvert(CheckedExprResult Value, std::optional<hir::TypeId> ExpectedType, core::SourceRange Span, bool EmitDiag)
    {
        if (Value.IsDivergent && ExpectedType.has_value())
        {
            Value.Type = *ExpectedType;
        }
        if (Value.isError() || Value.IsDivergent)
        {
            return Value;
        }
        if (!ExpectedType.has_value())
        {
            return landUntypedToDefault(std::move(Value), Span, EmitDiag);
        }

        const hir::TypeId Target = *ExpectedType;
        if (Target == Session.typeTable().builtinError())
        {
            return CheckedExprResult::error(Target);
        }
        const auto Plan = Conv.checkImplicitConversion(Value, Target, Active->Source, Span, EmitDiag);
        if (Plan.Rank == ConversionRank::Inviable)
        {
            return CheckedExprResult::error(Session.typeTable().builtinError());
        }
        return applyConversion(std::move(Value), Target, Plan.Action, Span);
    }
} // namespace ink::sema
