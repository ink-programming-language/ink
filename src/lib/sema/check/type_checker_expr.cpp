#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/hir/hir_builder.h"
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
                    const auto Domain = hir::binaryOpDomain(frontend::ast::cast<frontend::ast::BinaryExpr>(Expr)->Op);
                    if (Domain != hir::BinaryOpDomain::Arithmetic && Domain != hir::BinaryOpDomain::Bitwise && Domain != hir::BinaryOpDomain::Shift)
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
            const auto* Fn = Session.readFunctionSignature(Header.Def, Active->Source, Span);
            if (Fn == nullptr)
            {
                unsupportedSyntax(Span, "reference to an unresolved function signature");
                return Err;
            }
            hir::SemFuncSig Sig = Fn->Signature.CanonicalSig;
            Sig.Spelling = Sig.Abi == hir::AbiKind::Ink ? frontend::ast::FuncTypeSpelling::FuncPtr : frontend::ast::FuncTypeSpelling::Func;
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
            const auto RootLookup = Session.nameResolver().lookupUnqualified(CurrentScope, PathSegs[0], {}, 0U);
            if (RootLookup.has_value() && RootLookup->Kind == LookupOutcomeKind::ModuleNamespace && RootLookup->ModuleNode != nullptr)
            {
                const NamespaceTreeNode* Node = RootLookup->ModuleNode;
                std::size_t Idx = 1U;
                while (Idx + 1U < PathSegs.size() && Node != nullptr)
                {
                    const auto It = Node->Children.find(PathSegs[Idx]);
                    if (It == Node->Children.end())
                    {
                        break;
                    }
                    Node = It->second.get();
                    ++Idx;
                }
                if (Node != nullptr && Node->BoundModule.has_value() && Idx + 1U == PathSegs.size())
                {
                    VisibilityAccessContext Access;
                    Access.FromModule = Active->OwnerModule;
                    const auto Qual = Session.nameResolver().lookupQualifiedInModule(*Node->BoundModule, PathSegs.back(), Access, Active->Source, Expr.getSourceRange());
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
                        const ModuleInterface* TMod = Session.getModule(*Node->BoundModule);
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
                }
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
            if (Place.isError() || Place.expression() == nullptr)
            {
                return Err;
            }
            if (Place.Category == hir::PlaceCategory::Rvalue)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Expr.getSourceRange(), {}, "cannot take address of an rvalue"));
                return Err;
            }
            const bool IsConstPtr = Place.Category == hir::PlaceCategory::ConstPlace;
            const hir::TypeId PtrTy = Session.typeTable().internPointer(Place.Type, IsConstPtr);
            CheckedExprResult Out;
            Out.Type = PtrTy;
            Out.Payload = Active->Builder->buildAddressOf(Place.expression(), PtrTy, Expr.getSourceRange());
            if (Place.expression()->kind() == hir::HirExprKind::GlobalRef)
            {
                const auto* GRef = static_cast<const hir::HirGlobalRefExpr*>(Place.expression());
                Out.ConstValue = Session.constValPool().intern(ComptimeValue::makeGlobalAddr(PtrTy, GRef->GlobalDef, GRef->HostInstance));
            }
            return Out;
        }

        if (Expr.Op == frontend::ast::UnaryOpKind::Deref)
        {
            CheckedExprResult Ptr = checkExpr(Expr.Operand, CurrentScope, std::nullopt);
            if (Ptr.isError() || Ptr.expression() == nullptr)
            {
                return Err;
            }
            const hir::SemType& Info = Session.typeTable().get(Ptr.Type);
            if (Info.Kind != hir::SemTypeKind::Pointer)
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
                const bool Val = !Session.constValPool().get(*Operand.ConstValue).BoolVal;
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
            if (!ConversionChecker::isNumericScalarType(Info))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "+", "operand must be numeric"));
                return Err;
            }
            HirOp = hir::HirUnaryOpKind::Plus;
        }
        else if (Expr.Op == frontend::ast::UnaryOpKind::Minus)
        {
            if (!ConversionChecker::isSignedIntegerType(Info) && !ConversionChecker::isFloatType(Info))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "-", "unary '-' requires a signed integer or float"));
                return Err;
            }
            HirOp = hir::HirUnaryOpKind::Negate;
        }
        else if (Expr.Op == frontend::ast::UnaryOpKind::BitNot)
        {
            if (!ConversionChecker::isIntegerType(Info))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "~", "operand must be an integer"));
                return Err;
            }
            HirOp = hir::HirUnaryOpKind::BitNot;
        }
        else
        {
            return Err;
        }

        CheckedExprResult Out;
        Out.Type = Operand.Type;
        Out.Payload = Active->Builder->buildUnaryArith(HirOp, Operand.expression(), Out.Type, Expr.getSourceRange());
        static_cast<void>(ExpectedType);
        return Out;
    }

    bool TypeChecker::checkArithmeticOperand(frontend::ast::BinaryOpKind Op, hir::TypeId Type, core::SourceRange OpSpan)
    {
        const hir::SemType& TyInfo = Session.typeTable().get(Type);
        if (hir::binaryOpDomain(Op) == hir::BinaryOpDomain::Bitwise || Op == frontend::ast::BinaryOpKind::Mod)
        {
            if (!ConversionChecker::isIntegerType(TyInfo))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, {}, "integer op", "operator requires integer operands"));
                return false;
            }
        }
        else if (!ConversionChecker::isNumericScalarType(TyInfo))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, {}, "arithmetic op", "operator requires numeric operands"));
            return false;
        }
        return true;
    }

    bool TypeChecker::checkShiftOperands(hir::TypeId LhsType, CheckedExprResult& Rhs, core::SourceRange OpSpan, core::SourceRange RhsSpan)
    {
        const hir::SemType& LhsInfo = Session.typeTable().get(LhsType);
        if (!ConversionChecker::isIntegerType(LhsInfo))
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
            if (Rhs.untyped()->IntBits.isNegative())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaNegativeShift>(Active->Source, RhsSpan, {}, Rhs.untyped()->IntBits.toDecimalString(true), sema::formatTypeName(Session, LhsType)));
                return false;
            }
            Rhs = landUntypedToDefault(std::move(Rhs), RhsSpan);
        }
        if (Rhs.isError())
        {
            return false;
        }
        if (!Rhs.Type.valid() || !ConversionChecker::isIntegerType(Session.typeTable().get(Rhs.Type)))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, {}, "<< / >>", "shift count must be an integer"));
            return false;
        }
        if (Rhs.ConstValue.has_value())
        {
            const auto& Count = Session.constValPool().get(*Rhs.ConstValue);
            if (Count.Kind == ComptimeValueKind::SignedInt && Count.IntVal.isNegative())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaNegativeShift>(Active->Source, RhsSpan, {}, Count.IntVal.toDecimalString(true), sema::formatTypeName(Session, LhsType)));
                return false;
            }
            const auto Width = LhsInfo.Kind == hir::SemTypeKind::ISize || LhsInfo.Kind == hir::SemTypeKind::USize ? static_cast<std::uint32_t>(Session.target().pointerWidth()) : LhsInfo.BitWidth;
            if (const auto U64 = Count.IntVal.tryGetUInt64(); U64.has_value() && *U64 >= Width)
            {
                static_cast<void>(Session.diagEmitter().emitWarning<core::DiagnosticKind::SemaWarnShiftOutOfRange>(Active->Source, RhsSpan, {}, std::to_string(*U64), sema::formatTypeName(Session, LhsType)));
            }
        }
        return Rhs.expression() != nullptr;
    }

    CheckedExprResult TypeChecker::checkBinaryExpr(const frontend::ast::BinaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        const auto Domain = hir::binaryOpDomain(Expr.Op);
        if (Domain == hir::BinaryOpDomain::Unsupported)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, std::string(frontend::ast::binaryOpKindName(Expr.Op)), "unsupported operand domain"));
            return Err;
        }
        if (Domain == hir::BinaryOpDomain::Logical)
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
                const bool LV = Session.constValPool().get(*Lhs.ConstValue).BoolVal;
                const bool RV = Session.constValPool().get(*Rhs.ConstValue).BoolVal;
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
            const auto Value = Pool.intern(ComptimeValue::makeString(Lhs.Type, Pool.get(*Lhs.ConstValue).StringVal + Pool.get(*Rhs.ConstValue).StringVal));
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
            if (Domain == hir::BinaryOpDomain::Comparison)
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
            if ((Lhs.isUntypedFloat() || Rhs.isUntypedFloat()) && (Expr.Op == frontend::ast::BinaryOpKind::Mod || Domain == hir::BinaryOpDomain::Bitwise || Domain == hir::BinaryOpDomain::Shift))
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
        if (Domain == hir::BinaryOpDomain::Shift)
        {
            if (LhsUntyped && !RhsUntyped)
            {
                // Left is comptime_int, right is concrete integer: forward ExpectedType to left!
                Lhs = finalizeUntypedOrConvert(std::move(Lhs), ExpectedType, Expr.Left->getSourceRange());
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
            Out.Payload = Active->Builder->buildBinaryArith(hir::mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Lhs.Type, Expr.getSourceRange());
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
        if (Domain == hir::BinaryOpDomain::Comparison && Lhs.Type != Rhs.Type)
        {
            const hir::SemType& LI = Session.typeTable().get(Lhs.Type);
            const hir::SemType& RI = Session.typeTable().get(Rhs.Type);
            if (LI.Kind == hir::SemTypeKind::Pointer && RI.Kind == hir::SemTypeKind::Pointer && LI.ElementType == RI.ElementType)
            {
                const hir::TypeId ConstPtr = Session.typeTable().internPointer(LI.ElementType, true);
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
        if (Domain == hir::BinaryOpDomain::Comparison)
        {
            const bool EqAllowed = ConversionChecker::isNumericScalarType(TyInfo) || TyInfo.Kind == hir::SemTypeKind::Bool || TyInfo.Kind == hir::SemTypeKind::Char || TyInfo.Kind == hir::SemTypeKind::Pointer || TyInfo.Kind == hir::SemTypeKind::Function;
            const bool OrdAllowed = ConversionChecker::isNumericScalarType(TyInfo) || TyInfo.Kind == hir::SemTypeKind::Char || TyInfo.Kind == hir::SemTypeKind::Pointer;
            if ((isOrderingOp(Expr.Op) && !OrdAllowed) || (!isOrderingOp(Expr.Op) && !EqAllowed))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, Expr.OpSpan, {}, "comparison", "operands cannot be compared"));
                return Err;
            }
            CheckedExprResult Out;
            Out.Type = Session.typeTable().builtinBool();
            Out.Payload = Active->Builder->buildBinaryArith(hir::mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Out.Type, Expr.getSourceRange());
            return Out;
        }

        if (!checkArithmeticOperand(Expr.Op, Lhs.Type, Expr.OpSpan))
        {
            return Err;
        }

        CheckedExprResult Out;
        Out.Type = Lhs.Type;
        Out.Payload = Active->Builder->buildBinaryArith(hir::mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Out.Type, Expr.getSourceRange());
        return Out;
    }

    CheckedExprResult TypeChecker::checkIfExpr(const frontend::ast::IfExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        const hir::TypeId BoolTy = Session.typeTable().builtinBool();
        CheckedExprResult Cond = checkExpr(Expr.Condition, CurrentScope, BoolTy);
        Cond = finalizeUntypedOrConvert(std::move(Cond), BoolTy, Expr.Condition->getSourceRange());
        if (Cond.isError() || Cond.expression() == nullptr)
        {
            return Err;
        }

        if (Expr.IsComptime)
        {
            if (!Cond.ConstValue)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Active->Source, Expr.Condition->getSourceRange(), {}, "non-constant condition"));
                return Err;
            }
            if (Session.constValPool().get(*Cond.ConstValue).BoolVal)
            {
                return checkExpr(Expr.ThenExpr, CurrentScope, ExpectedType, Use);
            }
        }

        if (!Expr.IsComptime && Use == ExprUse::Callee)
        {
            Use = ExprUse::Value;
        }
        const auto CheckElse = [&]()
        {
            if (Expr.ElifBranches.empty())
            {
                return checkExpr(Expr.ElseExpr, CurrentScope, ExpectedType, Use);
            }
            const auto& Next = Expr.ElifBranches.front();
            frontend::ast::IfExpr Nested(Expr.IsComptime, Next.Condition, Next.ThenExpr, Expr.ElifBranches.subspan(1U), Expr.ElseExpr, Next.Span);
            return checkIfExpr(Nested, CurrentScope, ExpectedType, Use);
        };
        if (Expr.IsComptime)
        {
            return CheckElse();
        }
        auto ThenRes = checkExpr(Expr.ThenExpr, CurrentScope, ExpectedType, Use);
        auto ElseRes = CheckElse();

        if (ThenRes.isError() || ElseRes.isError())
        {
            return Err;
        }

        // A conditional can select a location. A divergent arm contributes no location or type.
        const auto& First = ThenRes.IsDivergent ? ElseRes : ThenRes;
        const auto& Second = ElseRes.IsDivergent ? ThenRes : ElseRes;
        const bool SelectsPlace = !First.IsDivergent && First.Category != hir::PlaceCategory::Rvalue && Second.Category != hir::PlaceCategory::Rvalue && First.Type == Second.Type;
        const hir::TypeId Unified = SelectsPlace ? First.Type : ExpectedType.has_value() ? *ExpectedType
                                                                                         : unifyBranchTypes(ThenRes, ElseRes, Expr.getSourceRange());
        if (!Unified.valid() || Unified == Session.typeTable().builtinError())
        {
            return Err;
        }

        const auto ThenSpan = Expr.ThenExpr->getSourceRange();
        const auto ElseSpan = Expr.ElifBranches.empty() ? Expr.ElseExpr->getSourceRange() : Expr.ElifBranches.front().Span;
        const auto Contextual = [](const CheckedExprResult& Arm)
        {
            return Arm.untyped() || Arm.isNullPtr() || Arm.conditional() || Arm.IsDivergent;
        };
        if (Use == ExprUse::Argument && !ExpectedType && Contextual(ThenRes) && Contextual(ElseRes) && !(ThenRes.IsDivergent && ElseRes.IsDivergent))
        {
            CheckedExprResult Deferred;
            Deferred.Type = Unified;
            Deferred.Payload = std::make_shared<ConditionalArgument>(Cond.expression(), std::move(ThenRes), std::move(ElseRes), ThenSpan, ElseSpan, Expr.getSourceRange());
            return Deferred;
        }

        ThenRes = finalizeUntypedOrConvert(std::move(ThenRes), Unified, ThenSpan);
        ElseRes = finalizeUntypedOrConvert(std::move(ElseRes), Unified, ElseSpan);
        if (ThenRes.isError() || ElseRes.isError() || ThenRes.expression() == nullptr || ElseRes.expression() == nullptr)
        {
            return Err;
        }

        CheckedExprResult Out;
        Out.Type = Unified;
        Out.IsDivergent = ThenRes.IsDivergent && ElseRes.IsDivergent;
        if (SelectsPlace)
        {
            Out.Category = First.Category == hir::PlaceCategory::MutablePlace && Second.Category == hir::PlaceCategory::MutablePlace ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace;
        }
        if (Cond.ConstValue)
        {
            Out.ConstValue = Session.constValPool().get(*Cond.ConstValue).BoolVal ? ThenRes.ConstValue : ElseRes.ConstValue;
        }
        Out.Payload = Active->Builder->buildConditional(Cond.expression(), ThenRes.expression(), ElseRes.expression(), Unified, Out.Category, false, Expr.getSourceRange());
        return Out;
    }

    hir::TypeId TypeChecker::unifyBranchTypes(const CheckedExprResult& Left, const CheckedExprResult& Right, core::SourceRange Span)
    {
        if (Left.IsDivergent || Right.IsDivergent)
        {
            const auto& Other = Left.IsDivergent ? Right : Left;
            if (Other.untyped() != nullptr)
            {
                return UntypedNumericEvaluator(Session).defaultConcreteTypeFor(Other.untyped()->Kind);
            }
            return Other.Type;
        }
        if (Left.isUntypedInt() && Right.isUntypedInt())
        {
            return UntypedNumericEvaluator(Session).defaultConcreteTypeFor(UntypedNumericKind::Int);
        }
        if (Left.isUntypedFloat() && Right.isUntypedFloat())
        {
            return UntypedNumericEvaluator(Session).defaultConcreteTypeFor(UntypedNumericKind::Float);
        }
        const bool LeftLiteral = Left.untyped() || Left.isNullPtr();
        const bool RightLiteral = Right.untyped() || Right.isNullPtr();
        if (LeftLiteral != RightLiteral)
        {
            return LeftLiteral ? Right.Type : Left.Type;
        }
        if (Left.conditional() && !Right.conditional())
        {
            return Right.Type;
        }
        if (Right.conditional() && !Left.conditional())
        {
            return Left.Type;
        }
        if (Left.Type == Right.Type)
        {
            return Left.Type;
        }
        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Active->Source, Span, {}, sema::formatTypeName(Session, Left.Type), sema::formatTypeName(Session, Right.Type), "conditional expression"));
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
        Value.Type = Target;
        if (std::holds_alternative<IdentityConversion>(Action))
        {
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
