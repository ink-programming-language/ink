#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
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

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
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
                UntypedNumericEvaluator NumEval(Session);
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
                UntypedNumericEvaluator NumEval(Session);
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
            return checkIdentifierExpr(*frontend::ast::cast<frontend::ast::IdentifierExpr>(Expr), CurrentScope, Use == ExprUse::Callee);

        case frontend::ast::ExprKind::MemberAccess:
            return checkMemberAccessExpr(*frontend::ast::cast<frontend::ast::MemberAccessExpr>(Expr), CurrentScope, Use == ExprUse::Callee);

        case frontend::ast::ExprKind::Unary:
            return checkUnaryExpr(*frontend::ast::cast<frontend::ast::UnaryExpr>(Expr), CurrentScope, ExpectedType);

        case frontend::ast::ExprKind::Binary:
            return checkBinaryExpr(*frontend::ast::cast<frontend::ast::BinaryExpr>(Expr), CurrentScope, ExpectedType);

        case frontend::ast::ExprKind::Call:
            return checkCallExpr(*frontend::ast::cast<frontend::ast::CallExpr>(Expr), CurrentScope);

        case frontend::ast::ExprKind::If:
            return checkIfExpr(*frontend::ast::cast<frontend::ast::IfExpr>(Expr), CurrentScope, ExpectedType, Use);

        case frontend::ast::ExprKind::Comptime:
            {
                const auto* Inner = frontend::ast::cast<frontend::ast::ComptimeExpr>(Expr)->Inner;
                auto Result = checkExpr(Inner, CurrentScope, ExpectedType);
                if (Result.isError() || Result.untyped() || Result.isNullPtr())
                {
                    return Result;
                }
                if (!Result.ConstValue)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Active->Source, Inner->getSourceRange(), {}, "non-constant expression"));
                    return Err;
                }
                const auto Type = Result.Type;
                const auto Value = *Result.ConstValue;
                return applyConversion(std::move(Result), Type, Value, Expr->getSourceRange());
            }

        default:
            unsupportedSyntax(Expr->getSourceRange(), frontend::ast::exprKindName(Expr->getKind()));
            return Err;
        }
    }

    CheckedExprResult TypeChecker::checkIdentifierExpr(const frontend::ast::IdentifierExpr& Expr, ScopeId CurrentScope, bool AllowOverloadSet)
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
            return checkResolvedReference(*FirstHdr, Lookup->Decls, Expr.getSourceRange(), AllowOverloadSet);
        }

        if (const auto Constant = Active->LocalConstants.find(FirstHdr->Def); Constant != Active->LocalConstants.end())
        {
            CheckedExprResult Out;
            Out.Type = Session.constValPool().get(Constant->second).Type;
            Out.ConstValue = Constant->second;
            Out.Payload = Active->Builder->buildConstVal(Constant->second, Out.Type, hir::PlaceCategory::Rvalue, Expr.getSourceRange());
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

    CheckedExprResult TypeChecker::checkResolvedReference(const SemDeclHeader& Header, std::span<const hir::DefId> Decls, core::SourceRange Span, bool AllowOverloadSet)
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
            if (AllowOverloadSet)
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
                Out.Type = Session.constValPool().get(*Value).Type;
                Out.ConstValue = *Value;
                Out.Payload = Active->Builder->buildConstVal(*Value, Out.Type, hir::PlaceCategory::Rvalue, Span);
                return Out;
            }
            return Err;
        }
        if (Active->IsComptimeOnly)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Active->Source, Span, {}, std::string(core::NamePool::instance().text(Header.Name))));
            return Err;
        }
        Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::GlobalDeclType, Header.Def), Active->Source, Span);
        const auto* Var = Session.findVarDetail(Header.Def);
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

    CheckedExprResult TypeChecker::checkMemberAccessExpr(const frontend::ast::MemberAccessExpr& Expr, ScopeId CurrentScope, bool AllowOverloadSet)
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
                    return checkResolvedReference(*FirstHdr, Qual->Decls, Expr.getSourceRange(), AllowOverloadSet);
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
            CheckedExprResult Place = checkExpr(Expr.Operand, CurrentScope, std::nullopt);
            if (Place.isError())
            {
                return Err;
            }
            if (Place.Category == hir::PlaceCategory::Rvalue || Place.expression() == nullptr)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Expr.getSourceRange(), {}, "cannot take address of an rvalue"));
                return Err;
            }
            const bool IsConstPtr = Place.Category == hir::PlaceCategory::ConstPlace;
            const hir::TypeId PtrTy = Session.typeTable().internPointer(Place.Type, IsConstPtr ? hir::Qualifier::Const : hir::Qualifier::Mut);
            CheckedExprResult Out;
            Out.Type = PtrTy;
            Out.Payload = Active->Builder->buildAddressOf(Place.expression(), PtrTy, Expr.getSourceRange());
            if (Place.expression()->kind() == hir::HirExprKind::GlobalRef)
            {
                const auto* GRef = hir::cast<hir::HirGlobalRefExpr>(Place.expression());
                Out.ConstValue = Session.constValPool().intern(ComptimeValue::makeGlobalAddr(PtrTy, GRef->GlobalDef, GRef->HostInstance));
            }
            return Out;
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

        // Pure untyped numeric unary folding!
        if (Operand.untyped() != nullptr)
        {
            UntypedNumericEvaluator NumEval(Session);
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
            if (!hir::isIntegerType(Info))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "~", "operand must be an integer"));
                return Err;
            }
            HirOp = hir::HirUnaryOpKind::BitNot;
        }
        else
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "unary op", "unsupported unary operator"));
            return Err;
        }

        CheckedExprResult Out;
        Out.Type = Operand.Type;
        Out.Payload = Active->Builder->buildUnaryArith(HirOp, Operand.expression(), Out.Type, Expr.getSourceRange());
        if (Operand.ConstValue.has_value())
        {
            Out.ConstValue = tryFoldUnaryConst(HirOp, Out.Type, *Operand.ConstValue);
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

    CheckedExprResult TypeChecker::checkBinaryExpr(const frontend::ast::BinaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType)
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
            if (Lhs.ConstValue.has_value() && Rhs.ConstValue.has_value())
            {
                const bool LV = Session.constValPool().get(*Lhs.ConstValue).boolValue();
                const bool RV = Session.constValPool().get(*Rhs.ConstValue).boolValue();
                const bool Res = Expr.Op == frontend::ast::BinaryOpKind::LogicalOr ? (LV || RV) : (LV && RV);
                Out.ConstValue = Session.constValPool().intern(ComptimeValue::makeBool(BoolTy, Res));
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
            UntypedNumericEvaluator NumEval(Session);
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

        // Shift operations with at least one concrete side.
        if (Domain == BinaryOpDomain::Shift)
        {
            if (LhsUntyped && !RhsUntyped)
            {
                // Left is comptime_int, right is concrete integer: forward ExpectedType only when it is a concrete integer!
                const std::optional<hir::TypeId> ShiftExpected = (ExpectedType.has_value() && hir::isIntegerType(Session.typeTable().get(*ExpectedType))) ? ExpectedType : std::nullopt;
                Lhs = finalizeUntypedOrConvert(std::move(Lhs), ShiftExpected, Expr.Left->getSourceRange());
            }
            if (Lhs.isError() || Lhs.expression() == nullptr)
            {
                return Err;
            }
            if (!checkShiftOperands(Lhs.Type, Rhs, Expr.OpSpan, Expr.Right->getSourceRange()))
            {
                return Err;
            }
            CheckedExprResult Out;
            Out.Type = Lhs.Type;
            Out.Payload = Active->Builder->buildBinaryArith(mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Lhs.Type, Expr.getSourceRange());
            if (Lhs.ConstValue.has_value() && Rhs.ConstValue.has_value())
            {
                Out.ConstValue = tryFoldBinaryConst(Expr.Op, Lhs.Type, Out.Type, *Lhs.ConstValue, *Rhs.ConstValue);
            }
            return Out;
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
                const hir::TypeId ConstPtr = Session.typeTable().internPointer(LI.ElementType, hir::Qualifier::Const);
                if (!LI.IsConstQual)
                {
                    Lhs.Payload = Active->Builder->buildCast(hir::HirCastKind::ImplicitAddConst, Lhs.expression(), ConstPtr, Expr.Left->getSourceRange());
                    Lhs.Type = ConstPtr;
                }
                if (!RI.IsConstQual)
                {
                    Rhs.Payload = Active->Builder->buildCast(hir::HirCastKind::ImplicitAddConst, Rhs.expression(), ConstPtr, Expr.Right->getSourceRange());
                    Rhs.Type = ConstPtr;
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
            const bool EqAllowed = hir::isNumericScalarType(TyInfo) || TyInfo.Kind == hir::SemTypeKind::Bool || TyInfo.Kind == hir::SemTypeKind::Char || TyInfo.Kind == hir::SemTypeKind::Pointer || TyInfo.Kind == hir::SemTypeKind::Function;
            const bool OrdAllowed = hir::isNumericScalarType(TyInfo) || TyInfo.Kind == hir::SemTypeKind::Char || TyInfo.Kind == hir::SemTypeKind::Pointer;
            if ((isOrderingOp(Expr.Op) && !OrdAllowed) || (!isOrderingOp(Expr.Op) && !EqAllowed))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "comparison", "operands cannot be compared"));
                return Err;
            }
            CheckedExprResult Out;
            Out.Type = Session.typeTable().builtinBool();
            Out.Payload = Active->Builder->buildBinaryArith(mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Out.Type, Expr.getSourceRange());
            if (Lhs.ConstValue.has_value() && Rhs.ConstValue.has_value())
            {
                Out.ConstValue = tryFoldBinaryConst(Expr.Op, Lhs.Type, Out.Type, *Lhs.ConstValue, *Rhs.ConstValue);
            }
            return Out;
        }

        if (!checkArithmeticOperand(Expr.Op, Lhs.Type, Expr.OpSpan))
        {
            return Err;
        }

        CheckedExprResult Out;
        Out.Type = Lhs.Type;
        Out.Payload = Active->Builder->buildBinaryArith(mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Out.Type, Expr.getSourceRange());
        if (Lhs.ConstValue.has_value() && Rhs.ConstValue.has_value())
        {
            Out.ConstValue = tryFoldBinaryConst(Expr.Op, Lhs.Type, Out.Type, *Lhs.ConstValue, *Rhs.ConstValue);
        }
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
                if (!Cond.ConstValue.has_value())
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Active->Source, CondExpr->getSourceRange(), {}, "non-constant condition"));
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
            Conds.push_back(FlattenedCond{Cond.expression(), ConstBool, BranchSpan});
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
            return Arm.untyped() || Arm.isNullPtr() || Arm.conditional() || Arm.IsDivergent;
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

        const hir::TypeId Unified = SelectsPlace ? FirstNonDiv->Type : (ExpectedType.has_value() ? *ExpectedType : unifyBranchArmTypes(Arms, Expr.getSourceRange()));
        if (!Unified.valid() || Unified == Session.typeTable().builtinError())
        {
            return Err;
        }

        if (Use == ExprUse::Argument && !ExpectedType && AllContextual && !AllDivergent)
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
            if (Conds[Idx].ConstBool.has_value())
            {
                Combined.ConstValue = *Conds[Idx].ConstBool ? Arms[Idx].ConstValue : Acc.ConstValue;
            }
            Combined.Payload = Active->Builder->buildConditional(Conds[Idx].HirCond, Arms[Idx].expression(), Acc.expression(), Unified, OutCategory, false, Conds[Idx].Span);
            Acc = std::move(Combined);
        }
        return Acc;
    }

    hir::TypeId TypeChecker::unifyBranchArmTypes(std::span<const CheckedExprResult> Arms, core::SourceRange Span)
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
            else if (Arm.isNullPtr())
            {
                HasNullPtr = true;
            }
            else if (Arm.conditional())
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
        if (ConcreteType.has_value())
        {
            return *ConcreteType;
        }
        if (ConditionalType.has_value() && !HasNullPtr && !HasUntypedInt && !HasUntypedFloat)
        {
            return *ConditionalType;
        }
        if (HasNullPtr && !HasUntypedInt && !HasUntypedFloat && !ConditionalType.has_value())
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Active->Source, Span, {}));
            return Session.typeTable().builtinError();
        }
        if (HasUntypedInt && !HasUntypedFloat && !HasNullPtr)
        {
            return UntypedNumericEvaluator(Session).defaultConcreteTypeFor(UntypedNumericKind::Int);
        }
        if (HasUntypedFloat && !HasUntypedInt && !HasNullPtr)
        {
            return UntypedNumericEvaluator(Session).defaultConcreteTypeFor(UntypedNumericKind::Float);
        }

        const hir::TypeId FirstTy = HasUntypedInt ? Session.typeTable().builtinComptimeInt() : (HasUntypedFloat ? Session.typeTable().builtinComptimeFloat() : Session.typeTable().builtinUntypedNullptr());
        const hir::TypeId SecondTy = HasNullPtr && FirstTy != Session.typeTable().builtinUntypedNullptr() ? Session.typeTable().builtinUntypedNullptr() : (HasUntypedFloat && FirstTy != Session.typeTable().builtinComptimeFloat() ? Session.typeTable().builtinComptimeFloat() : ConditionalType.value_or(FirstTy));
        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Active->Source, Span, {}, sema::formatTypeName(Session, FirstTy), sema::formatTypeName(Session, SecondTy), "conditional expression"));
        return Session.typeTable().builtinError();
    }

    std::optional<hir::ConstValId> TypeChecker::tryFoldUnaryConst(hir::HirUnaryOpKind Op, hir::TypeId Type, hir::ConstValId OperandVal)
    {
        auto& Pool = Session.constValPool();
        const ComptimeValue& Val = Pool.get(OperandVal);
        const hir::SemType& Info = Session.typeTable().get(Type);

        if (Op == hir::HirUnaryOpKind::Plus)
        {
            return OperandVal;
        }
        if (Op == hir::HirUnaryOpKind::Negate)
        {
            if (hir::isSignedIntegerType(Info) && Val.Kind == ComptimeValueKind::SignedInt)
            {
                return Pool.intern(ComptimeValue::makeSignedInt(Type, Val.intValue().negated()));
            }
            if (Info.Kind == hir::SemTypeKind::Float32 && Val.Kind == ComptimeValueKind::Float32)
            {
                return Pool.intern(ComptimeValue::makeFloat32(Type, -Val.float32Value()));
            }
            if (Info.Kind == hir::SemTypeKind::Float64 && Val.Kind == ComptimeValueKind::Float64)
            {
                return Pool.intern(ComptimeValue::makeFloat64(Type, -Val.float64Value()));
            }
        }
        if (Op == hir::HirUnaryOpKind::BitNot)
        {
            if (hir::isSignedIntegerType(Info) && Val.Kind == ComptimeValueKind::SignedInt)
            {
                return Pool.intern(ComptimeValue::makeSignedInt(Type, Val.intValue().bitwiseNot()));
            }
            if (hir::isUnsignedIntegerType(Info) && Val.Kind == ComptimeValueKind::UnsignedInt)
            {
                return Pool.intern(ComptimeValue::makeUnsignedInt(Type, Val.intValue().bitwiseNot()));
            }
        }
        return std::nullopt;
    }

    std::optional<hir::ConstValId> TypeChecker::tryFoldBinaryConst(frontend::ast::BinaryOpKind Op, hir::TypeId OperandType, hir::TypeId ResultType, hir::ConstValId LhsVal, hir::ConstValId RhsVal)
    {
        auto& Pool = Session.constValPool();
        const ComptimeValue& L = Pool.get(LhsVal);
        const ComptimeValue& R = Pool.get(RhsVal);
        const hir::SemType& Info = Session.typeTable().get(OperandType);

        const auto CompareOrd = [&](std::strong_ordering Ord) -> std::optional<hir::ConstValId>
        {
            bool Res = false;
            switch (Op)
            {
            case frontend::ast::BinaryOpKind::Equal:
                Res = Ord == std::strong_ordering::equal;
                break;
            case frontend::ast::BinaryOpKind::NotEqual:
                Res = Ord != std::strong_ordering::equal;
                break;
            case frontend::ast::BinaryOpKind::Less:
                Res = Ord == std::strong_ordering::less;
                break;
            case frontend::ast::BinaryOpKind::LessEqual:
                Res = Ord == std::strong_ordering::less || Ord == std::strong_ordering::equal;
                break;
            case frontend::ast::BinaryOpKind::Greater:
                Res = Ord == std::strong_ordering::greater;
                break;
            case frontend::ast::BinaryOpKind::GreaterEqual:
                Res = Ord == std::strong_ordering::greater || Ord == std::strong_ordering::equal;
                break;
            default:
                return std::nullopt;
            }
            return Pool.intern(ComptimeValue::makeBool(ResultType, Res));
        };

        if (hir::isIntegerType(Info))
        {
            const bool Signed = hir::isSignedIntegerType(Info);
            const ComptimeValueKind ExpectedLhsKind = Signed ? ComptimeValueKind::SignedInt : ComptimeValueKind::UnsignedInt;
            if (L.Kind != ExpectedLhsKind)
            {
                return std::nullopt;
            }
            auto MakeInt = [&](core::IntegerBits Bits) -> hir::ConstValId
            {
                return Pool.intern(Signed ? ComptimeValue::makeSignedInt(ResultType, std::move(Bits)) : ComptimeValue::makeUnsignedInt(ResultType, std::move(Bits)));
            };

            if (Op == frontend::ast::BinaryOpKind::ShiftLeft || Op == frontend::ast::BinaryOpKind::ShiftRight)
            {
                if (R.Kind != ComptimeValueKind::SignedInt && R.Kind != ComptimeValueKind::UnsignedInt)
                {
                    return std::nullopt;
                }
                if (R.Kind == ComptimeValueKind::SignedInt && R.intValue().isNegative())
                {
                    return std::nullopt;
                }
                const auto Amount = R.intValue().tryGetUInt64();
                if (!Amount.has_value())
                {
                    return std::nullopt;
                }
                if (Op == frontend::ast::BinaryOpKind::ShiftLeft)
                {
                    return MakeInt(L.intValue().shiftLeftWrapping(*Amount));
                }
                return MakeInt(Signed ? L.intValue().shiftRightArithmetic(*Amount) : L.intValue().shiftRightLogical(*Amount));
            }

            if (R.Kind != ExpectedLhsKind)
            {
                return std::nullopt;
            }
            if (binaryOpDomain(Op) == BinaryOpDomain::Comparison)
            {
                const auto Ord = Signed ? L.intValue().compareSigned(R.intValue()) : L.intValue().compareUnsigned(R.intValue());
                return Ord.has_value() ? CompareOrd(*Ord) : std::nullopt;
            }

            std::optional<core::IntegerBits> Res;
            switch (Op)
            {
            case frontend::ast::BinaryOpKind::Add:
                Res = L.intValue().wrappingAdd(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::Sub:
                Res = L.intValue().wrappingSub(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::Mul:
                Res = L.intValue().wrappingMul(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::Div:
                if (R.intValue().isZero())
                {
                    return std::nullopt;
                }
                if (Signed)
                {
                    const auto Checked = L.intValue().checkedDivSigned(R.intValue());
                    if (!Checked.has_value())
                    {
                        return std::nullopt;
                    }
                    Res = *Checked;
                }
                else
                {
                    Res = L.intValue().wrappingDivUnsigned(R.intValue());
                }
                break;
            case frontend::ast::BinaryOpKind::Mod:
                if (R.intValue().isZero())
                {
                    return std::nullopt;
                }
                if (Signed)
                {
                    const auto Checked = L.intValue().checkedRemSigned(R.intValue());
                    if (!Checked.has_value())
                    {
                        return std::nullopt;
                    }
                    Res = *Checked;
                }
                else
                {
                    Res = L.intValue().wrappingRemUnsigned(R.intValue());
                }
                break;
            case frontend::ast::BinaryOpKind::BitAnd:
                Res = L.intValue().bitwiseAnd(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::BitOr:
                Res = L.intValue().bitwiseOr(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::BitXor:
                Res = L.intValue().bitwiseXor(R.intValue());
                break;
            default:
                return std::nullopt;
            }
            return Res.has_value() ? std::optional{MakeInt(std::move(*Res))} : std::nullopt;
        }

        if (Info.Kind == hir::SemTypeKind::Float32 && L.Kind == ComptimeValueKind::Float32 && R.Kind == ComptimeValueKind::Float32)
        {
            const float LV = L.float32Value();
            const float RV = R.float32Value();
            switch (Op)
            {
            case frontend::ast::BinaryOpKind::Add:
                return Pool.intern(ComptimeValue::makeFloat32(ResultType, LV + RV));
            case frontend::ast::BinaryOpKind::Sub:
                return Pool.intern(ComptimeValue::makeFloat32(ResultType, LV - RV));
            case frontend::ast::BinaryOpKind::Mul:
                return Pool.intern(ComptimeValue::makeFloat32(ResultType, LV * RV));
            case frontend::ast::BinaryOpKind::Div:
                return Pool.intern(ComptimeValue::makeFloat32(ResultType, LV / RV));
            case frontend::ast::BinaryOpKind::Equal:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV == RV));
            case frontend::ast::BinaryOpKind::NotEqual:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV != RV));
            case frontend::ast::BinaryOpKind::Less:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV < RV));
            case frontend::ast::BinaryOpKind::LessEqual:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV <= RV));
            case frontend::ast::BinaryOpKind::Greater:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV > RV));
            case frontend::ast::BinaryOpKind::GreaterEqual:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV >= RV));
            default:
                return std::nullopt;
            }
        }

        if (Info.Kind == hir::SemTypeKind::Float64 && L.Kind == ComptimeValueKind::Float64 && R.Kind == ComptimeValueKind::Float64)
        {
            const double LV = L.float64Value();
            const double RV = R.float64Value();
            switch (Op)
            {
            case frontend::ast::BinaryOpKind::Add:
                return Pool.intern(ComptimeValue::makeFloat64(ResultType, LV + RV));
            case frontend::ast::BinaryOpKind::Sub:
                return Pool.intern(ComptimeValue::makeFloat64(ResultType, LV - RV));
            case frontend::ast::BinaryOpKind::Mul:
                return Pool.intern(ComptimeValue::makeFloat64(ResultType, LV * RV));
            case frontend::ast::BinaryOpKind::Div:
                return Pool.intern(ComptimeValue::makeFloat64(ResultType, LV / RV));
            case frontend::ast::BinaryOpKind::Equal:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV == RV));
            case frontend::ast::BinaryOpKind::NotEqual:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV != RV));
            case frontend::ast::BinaryOpKind::Less:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV < RV));
            case frontend::ast::BinaryOpKind::LessEqual:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV <= RV));
            case frontend::ast::BinaryOpKind::Greater:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV > RV));
            case frontend::ast::BinaryOpKind::GreaterEqual:
                return Pool.intern(ComptimeValue::makeBool(ResultType, LV >= RV));
            default:
                return std::nullopt;
            }
        }

        if (Info.Kind == hir::SemTypeKind::Bool && L.Kind == ComptimeValueKind::Bool && R.Kind == ComptimeValueKind::Bool)
        {
            if (Op == frontend::ast::BinaryOpKind::Equal)
            {
                return Pool.intern(ComptimeValue::makeBool(ResultType, L.boolValue() == R.boolValue()));
            }
            if (Op == frontend::ast::BinaryOpKind::NotEqual)
            {
                return Pool.intern(ComptimeValue::makeBool(ResultType, L.boolValue() != R.boolValue()));
            }
        }

        if (Info.Kind == hir::SemTypeKind::Char && L.Kind == ComptimeValueKind::Char && R.Kind == ComptimeValueKind::Char)
        {
            return CompareOrd(L.charValue() <=> R.charValue());
        }

        return std::nullopt;
    }

    std::optional<hir::ConstValId> TypeChecker::tryFoldScalarCast(hir::HirCastKind Cast, hir::TypeId SrcType, hir::TypeId DstType, hir::ConstValId ValId)
    {
        auto& Pool = Session.constValPool();
        const ComptimeValue& Val = Pool.get(ValId);
        const hir::SemType& Src = Session.typeTable().get(SrcType);
        const hir::SemType& Dst = Session.typeTable().get(DstType);
        const auto& Target = Session.target();

        auto MakeInt = [&](core::IntegerBits Bits) -> hir::ConstValId
        {
            return Pool.intern(hir::isSignedIntegerType(Dst) ? ComptimeValue::makeSignedInt(DstType, std::move(Bits)) : ComptimeValue::makeUnsignedInt(DstType, std::move(Bits)));
        };

        switch (Cast)
        {
        case hir::HirCastKind::IntExtendOrTrunc:
            {
                if (Val.Kind != ComptimeValueKind::SignedInt && Val.Kind != ComptimeValueKind::UnsignedInt)
                {
                    return std::nullopt;
                }
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                const std::uint32_t SrcBits = Val.intValue().bitWidth();
                std::optional<core::IntegerBits> Res;
                if (DstBits < SrcBits)
                {
                    Res = Val.intValue().truncate(DstBits);
                }
                else if (DstBits > SrcBits)
                {
                    Res = hir::isSignedIntegerType(Src) ? Val.intValue().signExtend(DstBits) : Val.intValue().zeroExtend(DstBits);
                }
                else
                {
                    Res = Val.intValue();
                }
                return Res.has_value() ? std::optional{MakeInt(std::move(*Res))} : std::nullopt;
            }
        case hir::HirCastKind::FloatExtendOrTrunc:
            if (Src.Kind == hir::SemTypeKind::Float32 && Val.Kind == ComptimeValueKind::Float32 && Dst.Kind == hir::SemTypeKind::Float64)
            {
                return Pool.intern(ComptimeValue::makeFloat64(DstType, static_cast<double>(Val.float32Value())));
            }
            if (Src.Kind == hir::SemTypeKind::Float64 && Val.Kind == ComptimeValueKind::Float64 && Dst.Kind == hir::SemTypeKind::Float32)
            {
                return Pool.intern(ComptimeValue::makeFloat32(DstType, static_cast<float>(Val.float64Value())));
            }
            return std::nullopt;
        case hir::HirCastKind::IntToFloat:
            if (Val.Kind == ComptimeValueKind::SignedInt)
            {
                const auto V = Val.intValue().tryGetInt64();
                if (!V.has_value())
                {
                    return std::nullopt;
                }
                return Dst.Kind == hir::SemTypeKind::Float32 ? Pool.intern(ComptimeValue::makeFloat32(DstType, static_cast<float>(*V))) : Pool.intern(ComptimeValue::makeFloat64(DstType, static_cast<double>(*V)));
            }
            if (Val.Kind == ComptimeValueKind::UnsignedInt)
            {
                const auto V = Val.intValue().tryGetUInt64();
                if (!V.has_value())
                {
                    return std::nullopt;
                }
                return Dst.Kind == hir::SemTypeKind::Float32 ? Pool.intern(ComptimeValue::makeFloat32(DstType, static_cast<float>(*V))) : Pool.intern(ComptimeValue::makeFloat64(DstType, static_cast<double>(*V)));
            }
            return std::nullopt;
        case hir::HirCastKind::FloatToIntSaturating:
            {
                double V = 0.0;
                if (Src.Kind == hir::SemTypeKind::Float32 && Val.Kind == ComptimeValueKind::Float32)
                {
                    V = static_cast<double>(Val.float32Value());
                }
                else if (Src.Kind == hir::SemTypeKind::Float64 && Val.Kind == ComptimeValueKind::Float64)
                {
                    V = Val.float64Value();
                }
                else
                {
                    return std::nullopt;
                }
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                if (hir::isSignedIntegerType(Dst))
                {
                    std::int64_t Out = 0;
                    if (!std::isnan(V))
                    {
                        if (DstBits == 64U)
                        {
                            if (V >= 9223372036854775808.0)
                            {
                                Out = std::numeric_limits<std::int64_t>::max();
                            }
                            else if (V <= -9223372036854775808.0)
                            {
                                Out = std::numeric_limits<std::int64_t>::min();
                            }
                            else
                            {
                                Out = static_cast<std::int64_t>(std::trunc(V));
                            }
                        }
                        else
                        {
                            const std::int64_t MinV = -(std::int64_t{1} << (DstBits - 1U));
                            const std::int64_t MaxV = (std::int64_t{1} << (DstBits - 1U)) - 1;
                            if (V >= static_cast<double>(MaxV))
                            {
                                Out = MaxV;
                            }
                            else if (V <= static_cast<double>(MinV))
                            {
                                Out = MinV;
                            }
                            else
                            {
                                Out = static_cast<std::int64_t>(std::trunc(V));
                            }
                        }
                    }
                    const auto Bits = core::IntegerBits::fromSigned(DstBits, Out);
                    return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
                }
                std::uint64_t Out = 0U;
                if (!std::isnan(V) && V > 0.0)
                {
                    if (DstBits == 64U)
                    {
                        Out = V >= 18446744073709551616.0 ? std::numeric_limits<std::uint64_t>::max() : static_cast<std::uint64_t>(std::trunc(V));
                    }
                    else
                    {
                        const std::uint64_t MaxV = (std::uint64_t{1} << DstBits) - 1U;
                        Out = V >= static_cast<double>(MaxV) ? MaxV : static_cast<std::uint64_t>(std::trunc(V));
                    }
                }
                const auto Bits = core::IntegerBits::fromUnsigned(DstBits, Out);
                return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
            }
        case hir::HirCastKind::BoolToInt:
            if (Val.Kind == ComptimeValueKind::Bool)
            {
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                const auto Bits = core::IntegerBits::fromUnsigned(DstBits, Val.boolValue() ? 1U : 0U);
                return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
            }
            return std::nullopt;
        case hir::HirCastKind::CharToInt:
            if (Val.Kind == ComptimeValueKind::Char)
            {
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                const auto Bits = core::IntegerBits::fromUnsigned(DstBits, static_cast<std::uint64_t>(Val.charValue()));
                return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
            }
            return std::nullopt;
        case hir::HirCastKind::U8ToChar:
            if (Val.Kind == ComptimeValueKind::UnsignedInt)
            {
                return Pool.intern(ComptimeValue::makeChar(DstType, static_cast<char32_t>(Val.intValue().tryGetUInt64().value_or(0U))));
            }
            return std::nullopt;
        case hir::HirCastKind::BitCast:
            if (Src.Kind == hir::SemTypeKind::Float32 && Val.Kind == ComptimeValueKind::Float32 && hir::isIntegerType(Dst) && hir::integerBitWidth(Dst, Target) == 32U)
            {
                const auto Raw = std::bit_cast<std::uint32_t>(Val.float32Value());
                const auto Bits = core::IntegerBits::fromUnsigned(32U, Raw);
                return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
            }
            if (hir::isIntegerType(Src) && (Val.Kind == ComptimeValueKind::SignedInt || Val.Kind == ComptimeValueKind::UnsignedInt) && Val.intValue().bitWidth() == 32U && Dst.Kind == hir::SemTypeKind::Float32)
            {
                const auto Raw = static_cast<std::uint32_t>(Val.intValue().tryGetUInt64().value_or(0U));
                return Pool.intern(ComptimeValue::makeFloat32(DstType, std::bit_cast<float>(Raw)));
            }
            if (Src.Kind == hir::SemTypeKind::Float64 && Val.Kind == ComptimeValueKind::Float64 && hir::isIntegerType(Dst) && hir::integerBitWidth(Dst, Target) == 64U)
            {
                const auto Raw = std::bit_cast<std::uint64_t>(Val.float64Value());
                const auto Bits = core::IntegerBits::fromUnsigned(64U, Raw);
                return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
            }
            if (hir::isIntegerType(Src) && (Val.Kind == ComptimeValueKind::SignedInt || Val.Kind == ComptimeValueKind::UnsignedInt) && Val.intValue().bitWidth() == 64U && Dst.Kind == hir::SemTypeKind::Float64)
            {
                const auto Raw = Val.intValue().tryGetUInt64().value_or(0U);
                return Pool.intern(ComptimeValue::makeFloat64(DstType, std::bit_cast<double>(Raw)));
            }
            if (hir::isIntegerType(Src) && hir::isIntegerType(Dst) && (Val.Kind == ComptimeValueKind::SignedInt || Val.Kind == ComptimeValueKind::UnsignedInt) && Val.intValue().bitWidth() == hir::integerBitWidth(Dst, Target))
            {
                return MakeInt(Val.intValue());
            }
            return std::nullopt;
        default:
            return std::nullopt;
        }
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
            UntypedNumericEvaluator NumEval(Session);
            const auto Narrowed = NumEval.narrowUntypedToConcrete(*Value.untyped(), std::nullopt, Active->Source, Span, EmitDiag);
            if (!Narrowed.has_value())
            {
                return CheckedExprResult::error(Session.typeTable().builtinError());
            }
            const auto Type = NumEval.defaultConcreteTypeFor(Value.untyped()->Kind);
            return applyConversion(std::move(Value), Type, *Narrowed, Span);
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
        else if (const auto* Cast = std::get_if<hir::HirCastKind>(&Action))
        {
            Value.Payload = Active->Builder->buildCast(*Cast, Value.expression(), Target, Span);
            if (SrcConst.has_value())
            {
                Value.ConstValue = tryFoldScalarCast(*Cast, SrcType, Target, *SrcConst);
            }
        }
        else
        {
            const auto& Plan = *std::get<std::shared_ptr<const ConditionalConversion>>(Action);
            const auto& Branch = *Value.conditional();
            const auto Then = applyConversion(Branch.ThenValue, Target, Plan.ThenAction, Branch.ThenSpan);
            const auto Else = applyConversion(Branch.ElseValue, Target, Plan.ElseAction, Branch.ElseSpan);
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
        const auto Plan = ConversionChecker(Session).checkImplicitConversion(Value, Target, Active->Source, Span, EmitDiag);
        if (Plan.Rank == ConversionRank::Inviable)
        {
            return CheckedExprResult::error(Session.typeTable().builtinError());
        }
        return applyConversion(std::move(Value), Target, Plan.Action, Span);
    }
} // namespace ink::sema
