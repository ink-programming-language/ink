#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/qualified_path_util.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "scalar_constant_folder.h"
#include "type_checker_diagnostics.h"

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
            INK_RETURN_IF(hir::isNumericScalarType(Type) || Type.Kind == hir::SemTypeKind::Char || Type.Kind == hir::SemTypeKind::Pointer, true);
            return !Ordering && (Type.Kind == hir::SemTypeKind::Bool || (Type.Kind == hir::SemTypeKind::Function && Type.FuncSig && hir::isSingleSlotFunction(*Type.FuncSig)));
        }
    } // namespace

    CheckedExprResult TypeChecker::checkBoolExpr(const frontend::ast::Expr* Expr, ScopeId CurrentScope, core::SourceRange FallbackSpan)
    {
        const hir::TypeId BoolTy = Session.typeTable().builtinBool();
        auto Value = checkExpr(Expr, CurrentScope, BoolTy);
        auto Result = finalizeUntypedOrConvert(std::move(Value), BoolTy, Expr != nullptr ? Expr->getSourceRange() : FallbackSpan);
        if (Active->Progress && !Active->Progress->Waiting)
        {
            // Resuming the right operand must not repeat a failed conversion.
            Active->Progress->Completed.insert_or_assign(Expr, Result);
        }
        return Result;
    }

    CheckedExprResult TypeChecker::buildConstantRvalue(hir::ConstValId Value, core::SourceRange Span)
    {
        CheckedExprResult Out;
        Out.Type = Session.constValPool().get(Value).Type;
        Out.ConstValue = Value;
        Out.Payload = Active->Builder->buildConstVal(Value, Out.Type, hir::PlaceCategory::Rvalue, Span);
        return Out;
    }

    CheckedExprResult TypeChecker::readComptimeValue(hir::ConstValId Value, core::SourceRange Span)
    {
        if (!Active->IsComptimeOnly)
        {
            INK_RETURN_IF(isNonNullMutablePointer(Value), errorExpr<core::DiagnosticKind::SemaMaterializeMutablePtrForbidden>(Span));
            Value = canonicalizeFloatForRuntime(Session, Value);
        }
        return buildConstantRvalue(Value, Span);
    }

    CheckedExprResult TypeChecker::checkExpr(const frontend::ast::Expr* Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use)
    {
        auto* Progress = Active->Progress;
        INK_RETURN_IF(Progress == nullptr, checkExprImpl(Expr, CurrentScope, ExpectedType, Use));
        // A pending child stops subsequent siblings. On resumption only the
        // path to that reference needs work, not the completed subtrees.
        INK_RETURN_IF(Progress->Waiting != nullptr, CheckedExprResult::error(Session.typeTable().builtinError()));
        if (const auto Found = Progress->Completed.find(Expr); Found != Progress->Completed.end())
        {
            return Found->second;
        }
        auto Result = checkExprImpl(Expr, CurrentScope, ExpectedType, Use);
        if (Progress->Waiting == nullptr)
        {
            Progress->Completed.emplace(Expr, Result);
        }
        return Result;
    }

    CheckedExprResult TypeChecker::checkExprImpl(const frontend::ast::Expr* Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        INK_RETURN_IF(Expr == nullptr, Err);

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
                    INK_RETURN_IF(Op != frontend::ast::UnaryOpKind::Plus && Op != frontend::ast::UnaryOpKind::Minus && Op != frontend::ast::UnaryOpKind::BitNot, Err);
                    break;
                }
            case frontend::ast::ExprKind::Binary:
                {
                    const auto Domain = binaryOpDomain(frontend::ast::cast<frontend::ast::BinaryExpr>(Expr)->Op);
                    INK_RETURN_IF(Domain != BinaryOpDomain::Arithmetic && Domain != BinaryOpDomain::Bitwise && Domain != BinaryOpDomain::Shift, Err);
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
                INK_RETURN_IF(!Val.has_value(), Err);
                CheckedExprResult Out;
                Out.Type = Session.typeTable().builtinComptimeInt();
                Out.Payload = *Val;
                return Out;
            }

        case frontend::ast::ExprKind::FloatLiteral:
            {
                const auto* Lit = frontend::ast::cast<frontend::ast::FloatLiteralExpr>(Expr);
                const auto Val = NumEval.parseFloatLiteral(Lit->RawText, Active->Source, Expr->getSourceRange());
                INK_RETURN_IF(!Val.has_value(), Err);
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
                return buildConstantRvalue(ValId, Expr->getSourceRange());
            }

        case frontend::ast::ExprKind::CharLiteral:
            {
                const auto* Lit = frontend::ast::cast<frontend::ast::CharLiteralExpr>(Expr);
                const hir::TypeId CharTy = Session.typeTable().builtinChar();
                const hir::ConstValId ValId = Session.constValPool().intern(ComptimeValue::makeChar(CharTy, Lit->Value));
                return buildConstantRvalue(ValId, Expr->getSourceRange());
            }

        case frontend::ast::ExprKind::StringLiteral:
            {
                const auto* Lit = frontend::ast::cast<frontend::ast::StringLiteralExpr>(Expr);
                INK_RETURN_IF(!Session.wellKnownItems().isBound(WellKnownItemKind::StringType), errorExpr<core::DiagnosticKind::SemaUndefinedSymbol>(Expr->getSourceRange(), builtinStringPath()));
                const hir::TypeId StrTy = Session.typeTable().builtinString();
                const hir::ConstValId ValId = Session.constValPool().intern(ComptimeValue::makeString(StrTy, std::string(Lit->Decoded)));
                return buildConstantRvalue(ValId, Expr->getSourceRange());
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
        case frontend::ast::ExprKind::MemberAccess:
            {
                auto Ref = Expr->getKind() == frontend::ast::ExprKind::Identifier ? checkIdentifierExpr(*frontend::ast::cast<frontend::ast::IdentifierExpr>(Expr), CurrentScope, Use) : checkMemberAccessExpr(*frontend::ast::cast<frontend::ast::MemberAccessExpr>(Expr), CurrentScope, Use);
                INK_RETURN_IF(Ref.overloads().empty() || Use == ExprUse::Callee, Ref);
                INK_RETURN_IF(ExpectedType, finalizeUntypedOrConvert(std::move(Ref), ExpectedType, Expr->getSourceRange()));
                // The opposite operand or each call candidate supplies a separate target signature.
                INK_RETURN_IF(Use == ExprUse::Argument || Use == ExprUse::EqualityOperand, Ref);
                const auto* First = Session.findLoadedDeclHeader(Ref.overloads().front());
                return errorExpr<core::DiagnosticKind::SemaAmbiguousOverload>(Expr->getSourceRange(), core::NamePool::instance().text(First->Name));
            }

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
                CheckedExprResult Result;
                {
                    const ScopedValue ComptimeGuard(Active->IsComptimeOnly, true);
                    Result = checkExpr(Inner, CurrentScope, ExpectedType);
                    // An inline comptime expression can add const before its result enters the runtime slot.
                    if (ExpectedType && Result.Type != *ExpectedType && Result.ConstValue && isNonNullMutablePointer(*Result.ConstValue))
                    {
                        Result = finalizeUntypedOrConvert(std::move(Result), ExpectedType, Inner->getSourceRange());
                    }
                }
                INK_RETURN_IF(Result.isError() || Result.untyped() || Result.isNullPtr(), Result);
                INK_RETURN_IF(!requireConstant(Result, Inner->getSourceRange(), "non-constant expression"), Err);
                if (!Active->IsComptimeOnly && Use == ExprUse::Argument && !ExpectedType && isNonNullMutablePointer(*Result.ConstValue))
                {
                    // The selected parameter determines whether the address can become read-only.
                    Result.PendingMaterialization = Expr->getSourceRange();
                    return Result;
                }
                return readComptimeValue(*Result.ConstValue, Expr->getSourceRange());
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
        const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(CurrentScope, Expr.Name, {}, UseOrder));
        INK_RETURN_IF(!Lookup, Err);

        const std::string NameStr(core::NamePool::instance().text(Expr.Name));
        // A soft predeclaration is available only after lexical lookup misses.
        if (Use == ExprUse::Callee && Lookup->Kind == LookupOutcomeKind::NotFound)
        {
            const auto* Form = std::ranges::find(SpecialForms, NameStr, &SpecialFormDescriptor::Name);
            if (Form != std::end(SpecialForms))
            {
                if (const auto Def = Session.wellKnownItems().tryGet(Form->Kind))
                {
                    CheckedExprResult Result;
                    Result.Payload = CheckedExprResult::OverloadSet{*Def};
                    return Result;
                }
            }
        }
        INK_RETURN_IF(Lookup->Kind == LookupOutcomeKind::ForbiddenInitHookRef, errorExpr<core::DiagnosticKind::SemaInitHookDirectReferenceForbidden>(Expr.getSourceRange(), NameStr));
        INK_RETURN_IF(Lookup->Kind == LookupOutcomeKind::BlockedOuterLocalCapture, errorExpr<core::DiagnosticKind::SemaBlockedOuterLocalCapture>(Expr.getSourceRange(), "local function or closure", NameStr, "outer runtime variable cannot be captured implicitly"));
        INK_RETURN_IF(Lookup->Kind != LookupOutcomeKind::Decls || Lookup->Decls.empty(), errorExpr<core::DiagnosticKind::SemaUndefinedSymbol>(Expr.getSourceRange(), NameStr));

        // Check if this refers to a function or overload set.
        const SemDeclHeader* FirstHdr = Session.findLoadedDeclHeader(Lookup->Decls.front());
        INK_RETURN_IF(FirstHdr == nullptr, Err);

        INK_RETURN_IF(FirstHdr->Kind == SemDeclKind::Function || FirstHdr->Kind == SemDeclKind::GlobalVar || (Use == ExprUse::Callee && FirstHdr->Kind == SemDeclKind::BuiltinIntrinsic), checkResolvedReference(*FirstHdr, Lookup->Decls, Expr, Use));

        if (const auto Local = Active->ComptimeLocals.find(FirstHdr->Def); Local != Active->ComptimeLocals.end())
        {
            INK_RETURN_IF(!Local->second.Value, errorExpr<core::DiagnosticKind::SemaUseOfUninitializedVar>(Expr.getSourceRange(), NameStr));
            return readComptimeValue(*Local->second.Value, Expr.getSourceRange());
        }

        // Check local variable / param slot.
        if (const auto SlotIt = Active->LocalSlotsByDef.find(FirstHdr->Def); SlotIt != Active->LocalSlotsByDef.end())
        {
            const SemVarDetail* Var = Session.findVarDetail(FirstHdr->Def);
            const hir::TypeId VarTy = Var != nullptr ? Var->Type : Session.typeTable().builtinError();
            INK_RETURN_IF(!VarTy.valid() || VarTy == Session.typeTable().builtinError(), Err);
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
            Out.Category = Var->Mutability == frontend::ast::MutabilityKind::Var ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace;
            Out.Payload = Active->Builder->buildSlotRef(SlotIt->second, VarTy, Out.Category, Expr.getSourceRange());
            return Out;
        }

        INK_RETURN_IF(Active->IsComptimeOnly && (FirstHdr->Kind == SemDeclKind::LocalVar || FirstHdr->Kind == SemDeclKind::Param), errorExpr<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Expr.getSourceRange(), NameStr));
        if (FirstHdr->Kind != SemDeclKind::LocalVar)
        {
            unsupportedSyntax(Expr.getSourceRange(), "declaration in value position");
        }
        return Err;
    }

    CheckedExprResult TypeChecker::checkResolvedReference(const SemDeclHeader& Header, std::span<const hir::DefId> Decls, const frontend::ast::Expr& Reference, ExprUse Use)
    {
        const auto Span = Reference.getSourceRange();
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        CheckedExprResult Out;
        if (Header.Kind == SemDeclKind::Function || Header.Kind == SemDeclKind::BuiltinIntrinsic)
        {
            INK_RETURN_IF(Header.isInitHook(), errorExpr<core::DiagnosticKind::SemaInitHookDirectReferenceForbidden>(Span, std::string(core::NamePool::instance().text(Header.Name))));
            if (Use == ExprUse::Callee || Decls.size() != 1U)
            {
                Out.Payload = CheckedExprResult::OverloadSet(Decls.begin(), Decls.end());
                return Out;
            }
            INK_RETURN_IF(Header.IsComptime, errorExpr<core::DiagnosticKind::SemaComptimeFuncCalledInRuntime>(Span, std::string(core::NamePool::instance().text(Header.Name))));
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
            if (Active->Progress && Active->Progress->TypeOnly)
            {
                // The skipped side still needs a type check. This reference is
                // confined to scratch HIR and never forces the constant's value.
                const auto* Detail = requireGlobalDeclType(Header.Def, Active->Source, Span);
                INK_RETURN_IF(!Detail, Err);
                if (Detail->TypeSyntax && Detail->Type.valid())
                {
                    Out.Type = Detail->Type;
                    Out.Payload = Active->Builder->buildGlobalRef(Header.Def, nullptr, Out.Type, hir::PlaceCategory::Rvalue, Span);
                    return Out;
                }
            }
            auto Value = Session.findComptimeConstVal(Header.Def, nullptr);
            if (Value.has_value())
            {
                Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::ComptimeConstEval, Header.Def), Active->Source, Span);
            }
            else if (auto* Progress = Active->Progress)
            {
                Progress->Waiting = &Reference;
                Progress->Dependency = Header.Def;
                Progress->Source = Active->Source;
                return Err;
            }
            else if (evalComptimeConstDecl(Header.Def, Active->Source, Span))
            {
                Value = Session.findComptimeConstVal(Header.Def, nullptr);
            }
            INK_RETURN_IF(Value.has_value(), readComptimeValue(*Value, Span));
            return Err;
        }
        INK_RETURN_IF(Active->IsComptimeOnly && Use != ExprUse::AddressOf, errorExpr<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Span, std::string(core::NamePool::instance().text(Header.Name))));
        const auto* Var = requireGlobalDeclType(Header.Def, Active->Source, Span);
        if (Var != nullptr && !Var->Type.valid() && Var->TypeSyntax == nullptr && Var->DefaultExprAst != nullptr)
        {
            hir::HirGlobalVar IgnoredVar;
            const hir::HirFuncBody* IgnoredDyn = nullptr;
            INK_RETURN_IF(!checkGlobalVarInit(Header.Def, IgnoredVar, IgnoredDyn), Err);
            Var = Session.findVarDetail(Header.Def);
        }
        else if (Var != nullptr && Var->TypeSyntax == nullptr && Var->Type.valid() && Use != ExprUse::AddressOf)
        {
            // A cached inferred type is produced by the initializer itself.
            Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::GlobalInitValue, Header.Def), Active->Source, Span);
        }
        if (Var == nullptr || !Var->Type.valid())
        {
            unsupportedSyntax(Span, "reference to an unresolved global type");
            return Err;
        }
        INK_RETURN_IF(Var->Type == Err.Type, Err);
        Out.Type = Var->Type;
        Out.Category = Var->Mutability == frontend::ast::MutabilityKind::Var ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace;
        Out.Payload = Active->Builder->buildGlobalRef(Header.Def, nullptr, Out.Type, Out.Category, Span);
        return Out;
    }

    CheckedExprResult TypeChecker::checkMemberAccessExpr(const frontend::ast::MemberAccessExpr& Expr, ScopeId CurrentScope, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        // Module-qualified symbol access: mod.sym or a.b.sym.
        if (const auto PathSegs = flattenQualifiedExprPath(&Expr); PathSegs.has_value())
        {
            const std::uint32_t UseOrder = Session.nameResolver().scope(CurrentScope).CurrentOrder;
            const auto Qual = Session.unwrapModuleLoad(Session.nameResolver().resolveQualifiedPath(CurrentScope, *PathSegs, {}, UseOrder, Active->Source, Expr.getSourceRange()));
            INK_RETURN_IF(!Qual, Err);
            INK_RETURN_IF(diagnoseQualifiedLookupFailure(Session, *Qual, *PathSegs, Active->Source, Expr.getSourceRange()), Err);
            if (Qual->Kind == LookupOutcomeKind::Decls && !Qual->Decls.empty())
            {
                const SemDeclHeader* FirstHdr = Session.findLoadedDeclHeader(Qual->Decls.front());
                INK_RETURN_IF(FirstHdr != nullptr && (FirstHdr->Kind == SemDeclKind::Function || FirstHdr->Kind == SemDeclKind::GlobalVar || (Use == ExprUse::Callee && FirstHdr->Kind == SemDeclKind::BuiltinIntrinsic)), checkResolvedReference(*FirstHdr, Qual->Decls, Expr, Use));
            }
            if (Qual->RootWasModuleNamespace)
            {
                const std::size_t MissingIdx = std::min(Qual->FailedSegmentIndex, PathSegs->size() - 1U);
                return errorExpr<core::DiagnosticKind::SemaUndefinedSymbol>(Expr.getSourceRange(), std::string(core::NamePool::instance().text((*PathSegs)[MissingIdx])));
            }
        }

        // Scalar/pointer member access error in Phase 1.
        CheckedExprResult Base = checkExpr(Expr.Base, CurrentScope, std::nullopt);
        if (!Base.isError())
        {
            const std::string MemName = Expr.Member.isIdentifier() ? std::string(core::NamePool::instance().text(Expr.Member.identifier())) : std::string("<member>");
            return errorExpr<core::DiagnosticKind::SemaMemberNotFound>(Expr.getSourceRange(), sema::formatTypeName(Session, Base.Type), MemName);
        }
        return Err;
    }

    CheckedExprResult TypeChecker::buildAddressOfResult(CheckedExprResult Place, core::SourceRange Span, std::string_view RvalueMessage)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        INK_RETURN_IF(Place.isError(), Err);
        INK_RETURN_IF(Place.Category == hir::PlaceCategory::Rvalue || Place.expression() == nullptr, errorExpr<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Span, std::string(RvalueMessage)));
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
                return errorExpr<core::DiagnosticKind::SemaAdjacentPrefixSigns>(Expr.getSourceRange(), Plus ? "+" : "-", Plus ? "+= 1" : "-= 1");
            }
        }

        INK_RETURN_IF(Expr.Op == frontend::ast::UnaryOpKind::AddressOf, buildAddressOfResult(checkExpr(Expr.Operand, CurrentScope, std::nullopt, ExprUse::AddressOf), Expr.getSourceRange(), "cannot take address of an rvalue"));

        if (Expr.Op == frontend::ast::UnaryOpKind::Deref)
        {
            CheckedExprResult Ptr = checkExpr(Expr.Operand, CurrentScope, std::nullopt);
            INK_RETURN_IF(Ptr.isError(), Err);
            if (Ptr.untyped() != nullptr)
            {
                Ptr = landUntypedToDefault(std::move(Ptr), Expr.Operand != nullptr ? Expr.Operand->getSourceRange() : Expr.getSourceRange());
                INK_RETURN_IF(Ptr.isError(), Err);
            }
            const hir::SemType& Info = Session.typeTable().get(Ptr.Type);
            INK_RETURN_IF(Ptr.expression() == nullptr || Info.Kind != hir::SemTypeKind::Pointer, errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Expr.getSourceRange(), sema::formatTypeName(Session, Ptr.Type), "dereferenced"));
            const hir::PlaceCategory DerefCat = Info.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
            CheckedExprResult Out;
            Out.Type = Info.ElementType;
            Out.Category = DerefCat;
            Out.Payload = Active->Builder->buildDeref(Ptr.expression(), Info.ElementType, DerefCat, Expr.getSourceRange());
            return Out;
        }

        // Unary +, -, ~, ! do NOT forward ExpectedType downward when operand is runtime, but untyped propagates cleanly!
        CheckedExprResult Operand = checkExpr(Expr.Operand, CurrentScope, std::nullopt);
        INK_RETURN_IF(Operand.isError(), Err);

        INK_RETURN_IF(Expr.Op == frontend::ast::UnaryOpKind::LogicalNot && Operand.Type != Session.typeTable().builtinBool(), errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, "!", "operand must be 'bool'"));

        INK_RETURN_IF(Expr.Op == frontend::ast::UnaryOpKind::BitNot && !Operand.isUntypedInt() && !hir::isIntegerType(Session.typeTable().get(Operand.Type)), errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, "~", "operand must be an integer"));

        if (Operand.untyped() != nullptr)
        {
            const auto Res = NumEval.evalUnary(Expr.Op, *Operand.untyped(), Active->Source, Expr.getSourceRange());
            INK_RETURN_IF(!Res.has_value(), Err);
            CheckedExprResult Out;
            Out.Type = Res->Kind == UntypedNumericKind::Int ? Session.typeTable().builtinComptimeInt() : Session.typeTable().builtinComptimeFloat();
            Out.Payload = *Res;
            return Out;
        }

        const hir::SemType& Info = Session.typeTable().get(Operand.Type);
        hir::HirUnaryOpKind HirOp = hir::HirUnaryOpKind::Plus;
        if (Expr.Op == frontend::ast::UnaryOpKind::Plus)
        {
            INK_RETURN_IF(!hir::isNumericScalarType(Info), errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, "+", "operand must be numeric"));
            HirOp = hir::HirUnaryOpKind::Plus;
        }
        else if (Expr.Op == frontend::ast::UnaryOpKind::Minus)
        {
            INK_RETURN_IF(!hir::isSignedIntegerType(Info) && !hir::isFloatType(Info), errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, "-", "unary '-' requires a signed integer or float"));
            HirOp = hir::HirUnaryOpKind::Negate;
        }
        else if (Expr.Op == frontend::ast::UnaryOpKind::BitNot)
        {
            HirOp = hir::HirUnaryOpKind::BitNot;
        }
        else if (Expr.Op == frontend::ast::UnaryOpKind::LogicalNot)
        {
            HirOp = hir::HirUnaryOpKind::LogicalNot;
        }
        else
        {
            return errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, "unary op", "unsupported unary operator");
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
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, "integer op", "operator requires integer operands");
                return false;
            }
        }
        else if (!hir::isNumericScalarType(TyInfo))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, "arithmetic op", "operator requires numeric operands");
            return false;
        }
        return true;
    }

    bool TypeChecker::checkShiftOperands(hir::TypeId LhsType, CheckedExprResult& Rhs, core::SourceRange OpSpan, core::SourceRange RhsSpan)
    {
        const hir::SemType& LhsInfo = Session.typeTable().get(LhsType);
        if (!hir::isIntegerType(LhsInfo))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, "<< / >>", "left operand must be an integer");
            return false;
        }
        INK_RETURN_IF(Rhs.IsDivergent, true);
        if (Rhs.isUntypedInt())
        {
            Rhs = landUntypedToDefault(std::move(Rhs), RhsSpan);
        }
        INK_RETURN_IF(Rhs.isError(), false);
        if (!Rhs.Type.valid() || !hir::isIntegerType(Session.typeTable().get(Rhs.Type)))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Active->Source, OpSpan, "<< / >>", "shift count must be an integer");
            return false;
        }
        if (Rhs.ConstValue.has_value())
        {
            const auto& Count = Session.constValPool().get(*Rhs.ConstValue);
            if (Count.Kind == ComptimeValueKind::SignedInt && Count.intValue().isNegative())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNegativeShift>(Active->Source, RhsSpan, Count.intValue().toDecimalString(true), sema::formatTypeName(Session, LhsType));
                return false;
            }
            const std::uint32_t Width = hir::integerBitWidth(LhsInfo, Session.target());
            if (const auto U64 = Count.intValue().tryGetUInt64(); U64.has_value() && *U64 >= Width)
            {
                Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnShiftOutOfRange>(Active->Source, RhsSpan, std::to_string(*U64), sema::formatTypeName(Session, LhsType));
            }
        }
        return Rhs.expression() != nullptr;
    }

    CheckedExprResult TypeChecker::buildShift(const frontend::ast::BinaryExpr& Expr, CheckedExprResult Lhs, CheckedExprResult Rhs)
    {
        INK_RETURN_IF(Lhs.isError() || !Lhs.expression() || !checkShiftOperands(Lhs.Type, Rhs, Expr.OpSpan, Expr.Right->getSourceRange()), CheckedExprResult::error(Session.typeTable().builtinError()));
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
        INK_RETURN_IF(Domain == BinaryOpDomain::Unsupported, errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, std::string(frontend::ast::binaryOpKindName(Expr.Op)), "unsupported operand domain"));
        if (Domain == BinaryOpDomain::Logical)
        {
            const auto Lhs = checkBoolExpr(Expr.Left, CurrentScope);
            const bool IsOr = Expr.Op == frontend::ast::BinaryOpKind::LogicalOr;
            const bool ShortCircuit = Lhs.ConstValue && Session.constValPool().get(*Lhs.ConstValue).boolValue() == IsOr;
            std::optional<ScopedValue<bool>> SkipValue;
            if (ShortCircuit && Active->Progress)
            {
                SkipValue.emplace(Active->Progress->TypeOnly, true);
            }
            const auto Rhs = checkBoolExpr(Expr.Right, CurrentScope);
            INK_RETURN_IF(Lhs.isError() || Rhs.isError() || !Lhs.expression() || !Rhs.expression(), Err);
            CheckedExprResult Out;
            Out.Type = Session.typeTable().builtinBool();
            Out.Payload = Active->Builder->buildShortCircuitLogical(IsOr ? hir::HirLogicalOpKind::Or : hir::HirLogicalOpKind::And, Lhs.expression(), Rhs.expression(), Expr.getSourceRange());
            Out.Trap = Lhs.Trap;
            if (Lhs.ConstValue)
            {
                Out.ConstValue = ShortCircuit ? Lhs.ConstValue : Rhs.ConstValue;
                if (!ShortCircuit)
                {
                    Out.Trap = Rhs.Trap;
                }
            }
            return Out;
        }

        const bool IsEquality = Domain == BinaryOpDomain::Comparison && !isOrderingOp(Expr.Op);
        const auto OperandUse = IsEquality ? ExprUse::EqualityOperand : ExprUse::Value;
        CheckedExprResult Lhs = checkExpr(Expr.Left, CurrentScope, std::nullopt, OperandUse);
        CheckedExprResult Rhs = checkExpr(Expr.Right, CurrentScope, std::nullopt, OperandUse);
        INK_RETURN_IF(Lhs.isError() || Rhs.isError(), Err);
        if (IsEquality)
        {
            const auto MatchName = [&](CheckedExprResult& Name, const CheckedExprResult& Other, core::SourceRange Span)
            {
                INK_RETURN_IF(!Name.isFuncName() && Name.overloads().empty(), true);
                if (Other.Type.valid())
                {
                    const auto& Type = Session.typeTable().get(Other.Type);
                    if (Type.Kind == hir::SemTypeKind::Function && Type.FuncSig && hir::isSingleSlotFunction(*Type.FuncSig))
                    {
                        Name = finalizeUntypedOrConvert(std::move(Name), Other.Type, Span);
                        return !Name.isError();
                    }
                }
                if (!Name.overloads().empty())
                {
                    const auto* First = Session.findLoadedDeclHeader(Name.overloads().front());
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaAmbiguousOverload>(Active->Source, Span, core::NamePool::instance().text(First->Name));
                    return false;
                }
                return true;
            };
            INK_RETURN_IF(!MatchName(Lhs, Rhs, Expr.Left->getSourceRange()) || !MatchName(Rhs, Lhs, Expr.Right->getSourceRange()), Err);
        }

        if (Expr.Op == frontend::ast::BinaryOpKind::Add && Lhs.Type == Session.typeTable().builtinString() && Lhs.Type == Rhs.Type && Lhs.ConstValue && Rhs.ConstValue)
        {
            auto& Pool = Session.constValPool();
            const auto Value = Pool.intern(ComptimeValue::makeString(Lhs.Type, Pool.get(*Lhs.ConstValue).stringValue() + Pool.get(*Rhs.ConstValue).stringValue()));
            return buildConstantRvalue(Value, Expr.getSourceRange());
        }
        INK_RETURN_IF(Active->ConstantMode == ConstantExprMode::AttributeArgument && (!Lhs.isUntypedInt() || !Rhs.isUntypedInt()), Err);

        // Pure untyped numeric binary arithmetic & comparisons (256-bit exact comptime_int!).
        const bool LhsUntyped = Lhs.untyped() != nullptr;
        const bool RhsUntyped = Rhs.untyped() != nullptr;
        if (LhsUntyped && RhsUntyped)
        {
            INK_RETURN_IF(Lhs.untyped()->Kind != Rhs.untyped()->Kind, errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Expr.getSourceRange(), sema::formatTypeName(Session, Lhs.Type), sema::formatTypeName(Session, Rhs.Type)));
            if (Domain == BinaryOpDomain::Comparison)
            {
                const auto Cmp = NumEval.evalComparison(Expr.Op, *Lhs.untyped(), *Rhs.untyped(), Active->Source, Expr.getSourceRange());
                INK_RETURN_IF(!Cmp.has_value(), Err);
                const hir::TypeId BoolTy = Session.typeTable().builtinBool();
                const hir::ConstValId ValId = Session.constValPool().intern(ComptimeValue::makeBool(BoolTy, *Cmp));
                return buildConstantRvalue(ValId, Expr.getSourceRange());
            }
            INK_RETURN_IF((Lhs.isUntypedFloat() || Rhs.isUntypedFloat()) && (Expr.Op == frontend::ast::BinaryOpKind::Mod || Domain == BinaryOpDomain::Bitwise || Domain == BinaryOpDomain::Shift), errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, "float op", "operator is not supported for floating-point operands"));
            const auto Folded = NumEval.evalBinary(Expr.Op, *Lhs.untyped(), *Rhs.untyped(), Active->Source, Expr.getSourceRange());
            INK_RETURN_IF(!Folded.has_value(), Err);
            CheckedExprResult Out;
            Out.Type = Folded->Kind == UntypedNumericKind::Int ? Session.typeTable().builtinComptimeInt() : Session.typeTable().builtinComptimeFloat();
            Out.Payload = *Folded;
            return Out;
        }

        // An untyped null literal has no ordering. Converting it to the other
        // operand's type first would make it indistinguishable from a typed pointer.
        INK_RETURN_IF((Lhs.isNullPtr() || Rhs.isNullPtr()) && (Domain != BinaryOpDomain::Comparison || isOrderingOp(Expr.Op) || LhsUntyped || RhsUntyped), errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, std::string(frontend::ast::binaryOpKindName(Expr.Op)), "nullptr requires equality comparison with a typed pointer"));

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
            return errorExpr<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Expr.getSourceRange());
        }

        INK_RETURN_IF(Lhs.isError() || Rhs.isError() || Lhs.expression() == nullptr || Rhs.expression() == nullptr, Err);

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
                INK_RETURN_IF(Lhs.isError() || Rhs.isError(), Err);
            }
        }

        INK_RETURN_IF(Lhs.Type != Rhs.Type, errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Expr.getSourceRange(), sema::formatTypeName(Session, Lhs.Type), sema::formatTypeName(Session, Rhs.Type)));

        const hir::SemType& TyInfo = Session.typeTable().get(Lhs.Type);
        if (Domain == BinaryOpDomain::Comparison)
        {
            INK_RETURN_IF(!supportsComparison(TyInfo, isOrderingOp(Expr.Op)), errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, "comparison", "operands cannot be compared"));
            CheckedExprResult Out;
            Out.Type = Session.typeTable().builtinBool();
            Out.Payload = Active->Builder->buildBinaryArith(mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Out.Type, Expr.getSourceRange());
            foldBinaryConst(Session, Expr.Op, Lhs, Rhs, Expr.OpSpan, Out);
            return Out;
        }

        INK_RETURN_IF(!checkArithmeticOperand(Expr.Op, Lhs.Type, Expr.OpSpan), Err);

        CheckedExprResult Out;
        Out.Type = Lhs.Type;
        Out.Payload = Active->Builder->buildBinaryArith(mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Out.Type, Expr.getSourceRange());
        foldBinaryConst(Session, Expr.Op, Lhs, Rhs, Expr.OpSpan, Out);
        return Out;
    }

    CheckedExprResult TypeChecker::checkIfExpr(const frontend::ast::IfExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        if (Expr.IsComptime)
        {
            auto EvalComptimeCond = [&](const frontend::ast::Expr* CondExpr) -> std::optional<bool>
            {
                const ScopedValue ComptimeGuard(Active->IsComptimeOnly, true);
                const auto Cond = checkBoolExpr(CondExpr, CurrentScope);
                INK_RETURN_IF(Cond.isError() || Cond.expression() == nullptr, std::nullopt);
                INK_RETURN_IF(!requireConstant(Cond, CondExpr->getSourceRange(), "non-constant condition"), std::nullopt);
                return Session.constValPool().get(*Cond.ConstValue).boolValue();
            };

            const auto FirstCond = EvalComptimeCond(Expr.Condition);
            INK_RETURN_IF(!FirstCond.has_value(), Err);
            INK_RETURN_IF(*FirstCond, checkExpr(Expr.ThenExpr, CurrentScope, ExpectedType, Use));
            for (const auto& Elif : Expr.ElifBranches)
            {
                const auto NextCond = EvalComptimeCond(Elif.Condition);
                INK_RETURN_IF(!NextCond.has_value(), Err);
                INK_RETURN_IF(*NextCond, checkExpr(Elif.ThenExpr, CurrentScope, ExpectedType, Use));
            }
            return checkExpr(Expr.ElseExpr, CurrentScope, ExpectedType, Use);
        }

        if (Use == ExprUse::Callee || Use == ExprUse::EqualityOperand)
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
            const auto Cond = checkBoolExpr(CondExpr, CurrentScope);
            INK_RETURN_IF(Cond.isError() || Cond.expression() == nullptr, false);
            std::optional<bool> ConstBool;
            if (Cond.ConstValue.has_value())
            {
                ConstBool = Session.constValPool().get(*Cond.ConstValue).boolValue();
            }
            Conds.push_back(FlattenedCond{Cond.expression(), ConstBool, Cond.Trap, BranchSpan});
            return true;
        };

        INK_RETURN_IF(!CheckCond(Expr.Condition, Expr.getSourceRange()), Err);
        Arms.push_back(checkExpr(Expr.ThenExpr, CurrentScope, ExpectedType, Use));
        ArmSpans.push_back(Expr.ThenExpr->getSourceRange());

        for (const auto& Elif : Expr.ElifBranches)
        {
            INK_RETURN_IF(!CheckCond(Elif.Condition, Elif.Span), Err);
            Arms.push_back(checkExpr(Elif.ThenExpr, CurrentScope, ExpectedType, Use));
            ArmSpans.push_back(Elif.ThenExpr->getSourceRange());
        }

        Arms.push_back(checkExpr(Expr.ElseExpr, CurrentScope, ExpectedType, Use));
        ArmSpans.push_back(Expr.ElseExpr->getSourceRange());

        for (const auto& Arm : Arms)
        {
            INK_RETURN_IF(Arm.isError(), Err);
        }

        const CheckedExprResult* FirstNonDiv = nullptr;
        bool SelectsPlace = false;
        bool AllMutablePlace = true;
        bool AllDivergent = true;
        bool AllContextual = true;
        bool HasDeferredArm = false;
        bool NeedsSignature = false;
        const auto IsContextual = [](const CheckedExprResult& Arm)
        {
            return Arm.untyped() || Arm.isNullPtr() || Arm.conditional() || Arm.shift() || Arm.IsDivergent;
        };
        for (const auto& Arm : Arms)
        {
            AllContextual &= IsContextual(Arm);
            HasDeferredArm |= Arm.conditional() || Arm.shift() || Arm.PendingMaterialization.has_value();
            NeedsSignature |= !Arm.Type.valid();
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

        const bool Defer = Use == ExprUse::Argument && !ExpectedType && !SelectsPlace && !AllDivergent && (AllContextual || HasDeferredArm || NeedsSignature);
        hir::TypeId DeferredConflict;
        hir::TypeId Unified;
        if (!NeedsSignature)
        {
            Unified = SelectsPlace ? FirstNonDiv->Type : (ExpectedType ? *ExpectedType : unifyBranchArmTypes(Arms, Expr.getSourceRange(), Defer ? &DeferredConflict : nullptr));
        }
        INK_RETURN_IF((!Unified.valid() && !Defer) || Unified == Session.typeTable().builtinError(), Err);

        if (Defer)
        {
            CheckedExprResult Acc = std::move(Arms.back());
            core::SourceRange AccSpan = ArmSpans.back();
            for (std::size_t K = Conds.size(); K > 0U; --K)
            {
                const std::size_t Idx = K - 1U;
                CheckedExprResult Deferred;
                Deferred.Type = Unified;
                Deferred.Payload = std::make_shared<ConditionalArgument>(Conds[Idx].HirCond, std::move(Arms[Idx]), std::move(Acc), ArmSpans[Idx], AccSpan, Conds[Idx].Span, DeferredConflict);
                Acc = std::move(Deferred);
                AccSpan = Conds[Idx].Span;
            }
            return Acc;
        }

        for (std::size_t I = 0U; I < Arms.size(); ++I)
        {
            Arms[I] = finalizeUntypedOrConvert(std::move(Arms[I]), Unified, ArmSpans[I]);
            INK_RETURN_IF(Arms[I].isError() || Arms[I].expression() == nullptr, Err);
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
            Combined.Payload = Active->Builder->buildConditional(Conds[Idx].HirCond, Arms[Idx].expression(), Acc.expression(), Unified, OutCategory, hir::PackedAccess::Aligned, Conds[Idx].Span);
            Acc = std::move(Combined);
        }
        return Acc;
    }

    hir::TypeId TypeChecker::unifyBranchArmTypes(std::span<const CheckedExprResult> Arms, core::SourceRange Span, hir::TypeId* DeferredConflict)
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
            else if ((Arm.conditional() && !Arm.conditional()->ConflictingDefault.valid()) || Arm.shift())
            {
                if (!ConditionalType.has_value())
                {
                    ConditionalType = Arm.Type;
                }
                else if (*ConditionalType != Arm.Type)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Active->Source, Span, sema::formatTypeName(Session, *ConditionalType), sema::formatTypeName(Session, Arm.Type), "conditional expression");
                    return Session.typeTable().builtinError();
                }
            }
            else
            {
                if (DeferredConflict && Arm.conditional())
                {
                    *DeferredConflict = Arm.conditional()->ConflictingDefault;
                }
                if (!ConcreteType.has_value())
                {
                    ConcreteType = Arm.Type;
                }
                else if (*ConcreteType != Arm.Type)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Active->Source, Span, sema::formatTypeName(Session, *ConcreteType), sema::formatTypeName(Session, Arm.Type), "conditional expression");
                    return Session.typeTable().builtinError();
                }
            }
        }

        INK_RETURN_IF(AllDivergent, Arms.front().Type);
        const hir::TypeId NullTy = Session.typeTable().builtinUntypedNullptr();
        const auto IncompatibleArm = [&](const hir::SemType& Type) -> hir::TypeId
        {
            INK_RETURN_IF(HasUntypedInt && !hir::isIntegerType(Type), Session.typeTable().builtinComptimeInt());
            INK_RETURN_IF(HasUntypedFloat && !hir::isFloatType(Type), Session.typeTable().builtinComptimeFloat());
            INK_RETURN_IF(HasNullPtr && Type.Kind != hir::SemTypeKind::Pointer && !(Type.Kind == hir::SemTypeKind::Function && Type.FuncSig && hir::isSingleSlotFunction(*Type.FuncSig)), NullTy);
            return {};
        };
        if (ConcreteType.has_value())
        {
            const auto& Concrete = Session.typeTable().get(*ConcreteType);
            // A fixed parameter may still provide a different target. A variadic
            // argument has no such context and must retain the failed default.
            if (const auto Conflict = IncompatibleArm(Concrete); DeferredConflict && Conflict.valid())
            {
                *DeferredConflict = Conflict;
                return *ConcreteType;
            }
            if (ConditionalType.has_value() && *ConditionalType != *ConcreteType && *ConditionalType != NullTy)
            {
                const auto& Default = Session.typeTable().get(*ConditionalType);
                if (DeferredConflict && ((hir::isIntegerType(Default) && hir::isIntegerType(Concrete)) || (hir::isFloatType(Default) && hir::isFloatType(Concrete))))
                {
                    *DeferredConflict = *ConditionalType;
                    return *ConcreteType;
                }
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Active->Source, Span, sema::formatTypeName(Session, *ConditionalType), sema::formatTypeName(Session, *ConcreteType), "conditional expression");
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
                    INK_RETURN_IF(DeferredConflict, NullTy);
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Active->Source, Span);
                    return Session.typeTable().builtinError();
                }
            }
            else
            {
                const hir::SemType& CondInfo = Session.typeTable().get(*ConditionalType);
                INK_RETURN_IF(!IncompatibleArm(CondInfo).valid(), *ConditionalType);
            }
        }
        if (HasNullPtr && !HasUntypedInt && !HasUntypedFloat && !ConditionalType.has_value())
        {
            INK_RETURN_IF(DeferredConflict, NullTy);
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Active->Source, Span);
            return Session.typeTable().builtinError();
        }
        INK_RETURN_IF(HasUntypedInt && !HasUntypedFloat && !HasNullPtr && !ConditionalType.has_value(), NumEval.defaultConcreteTypeFor(UntypedNumericKind::Int));
        INK_RETURN_IF(HasUntypedFloat && !HasUntypedInt && !HasNullPtr && !ConditionalType.has_value(), NumEval.defaultConcreteTypeFor(UntypedNumericKind::Float));

        const hir::TypeId FirstTy = ConditionalType.value_or(HasUntypedInt ? Session.typeTable().builtinComptimeInt() : (HasUntypedFloat ? Session.typeTable().builtinComptimeFloat() : NullTy));
        const hir::TypeId SecondTy = HasUntypedInt && FirstTy != Session.typeTable().builtinComptimeInt() ? Session.typeTable().builtinComptimeInt() : (HasUntypedFloat && FirstTy != Session.typeTable().builtinComptimeFloat() ? Session.typeTable().builtinComptimeFloat() : NullTy);
        Session.diagEmitter().reportError<core::DiagnosticKind::SemaBranchTypeUnifyFailed>(Active->Source, Span, sema::formatTypeName(Session, FirstTy), sema::formatTypeName(Session, SecondTy), "conditional expression");
        return Session.typeTable().builtinError();
    }

    CheckedExprResult TypeChecker::landUntypedToDefault(CheckedExprResult Value, core::SourceRange Span, bool EmitDiag)
    {
        INK_RETURN_IF(Value.isError() || Value.IsDivergent, Value);
        if (Value.isNullPtr())
        {
            INK_RETURN_IF(EmitDiag, errorExpr<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Span));
            return CheckedExprResult::error(Session.typeTable().builtinError());
        }
        if (Value.untyped() != nullptr)
        {
            const auto Narrowed = NumEval.narrowUntypedToConcrete(*Value.untyped(), std::nullopt, Active->Source, Span, EmitDiag);
            INK_RETURN_IF(!Narrowed.has_value(), CheckedExprResult::error(Session.typeTable().builtinError()));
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
        if (const auto Pending = std::exchange(Value.PendingMaterialization, std::nullopt))
        {
            const auto Converted = applyConversion(std::move(Value), Target, Action, Span);
            INK_RETURN_IF(Converted.isError() || !requireConstant(Converted, *Pending, "non-constant argument"), CheckedExprResult::error(Session.typeTable().builtinError()));
            return readComptimeValue(*Converted.ConstValue, *Pending);
        }
        const hir::TypeId SrcType = Value.Type;
        const std::optional<hir::ConstValId> SrcConst = Value.ConstValue;
        Value.Type = Target;
        if (const auto* Selection = std::get_if<FunctionSelection>(&Action))
        {
            Value.Payload = Active->Builder->buildFuncRef(Selection->Def, nullptr, Target, Span);
            if (hir::isSingleSlotFunction(*Session.typeTable().get(Target).FuncSig))
            {
                Value.ConstValue = Session.constValPool().intern(ComptimeValue::makeFuncSym(Target, Selection->Def, nullptr));
                return Value;
            }
            return applyConversion(std::move(Value), Target, hir::HirCastKind::FuncNameToFuncValue, Span);
        }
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
            INK_RETURN_IF(Then.isError() || Else.isError(), CheckedExprResult::error(Session.typeTable().builtinError()));
            Value.Payload = Active->Builder->buildConditional(Branch.Condition, Then.expression(), Else.expression(), Target, Value.Category, hir::PackedAccess::Aligned, Branch.Span);
        }
        return Value;
    }

    CheckedExprResult TypeChecker::finalizeUntypedOrConvert(CheckedExprResult Value, std::optional<hir::TypeId> ExpectedType, core::SourceRange Span, bool EmitDiag)
    {
        if (Value.IsDivergent && ExpectedType.has_value())
        {
            Value.Type = *ExpectedType;
        }
        INK_RETURN_IF(Value.isError() || Value.IsDivergent, Value);
        INK_RETURN_IF(!ExpectedType.has_value(), landUntypedToDefault(std::move(Value), Span, EmitDiag));

        const hir::TypeId Target = *ExpectedType;
        INK_RETURN_IF(Target == Session.typeTable().builtinError(), CheckedExprResult::error(Target));
        const auto Plan = Conv.checkImplicitConversion(Value, Target, Active->Source, Span, EmitDiag);
        INK_RETURN_IF(Plan.Rank == ConversionRank::Inviable, CheckedExprResult::error(Session.typeTable().builtinError()));
        return applyConversion(std::move(Value), Target, Plan.Action, Span);
    }
} // namespace ink::sema
