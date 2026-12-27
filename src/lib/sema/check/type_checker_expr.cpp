#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/comptime/value_materializer.h"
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
#include "ink/sema/types/type_resolver.h"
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

        bool supportsComparison(const hir::SemType& Type, bool Ordering, const hir::TypeTable& Table) noexcept
        {
            if (Type.Kind == hir::SemTypeKind::Pointer)
            {
                return !Ordering || !hir::hasTypeFlag(Table.get(Type.ElementType).Flags, hir::TypeFlags::IsInterface);
            }
            INK_RETURN_IF(hir::isNumericScalarType(Type) || Type.Kind == hir::SemTypeKind::Char || Type.Kind == hir::SemTypeKind::String, true);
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

    CheckedExprResult TypeChecker::readComptimeValue(hir::ConstValId Value, core::SourceRange Span, MaterializeTargetKind Target)
    {
        if (!Active->IsComptimeOnly)
        {
            const auto& Constant = Session.constValPool().get(Value);
            const auto IsStatic = [&](hir::DefId Def, const hir::MonomorphKey* Instance)
            {
                INK_RETURN_IF(Session.findMaterializedGlobalInit(Def, Instance), true);
                if (Active->RequiredSources && !Instance)
                {
                    // A source encountered by an explicit comptime expression
                    // may be in this graph already. Defer its proof until the
                    // fixed point, even when the enclosing initializer itself
                    // will execute at run time.
                    Active->RequiredSources->push_back({Def, Active->Source, Span});
                    return true;
                }
                hir::HirGlobalVar Global;
                const hir::HirFuncBody* Dynamic = nullptr;
                return !Instance && checkGlobalVarInit(Def, Global, Dynamic) && Global.InitKind == hir::GlobalInitKind::StaticMaterialized;
            };
            const auto Snapshot = ValueMaterializer(Session, IsStatic).materializeToRuntimeConst(Constant, Constant.Type, Target, Active->Source, Span);
            INK_RETURN_IF(!Snapshot, CheckedExprResult::error(Session.typeTable().builtinError()));
            Value = *Snapshot;
        }
        return buildConstantRvalue(Value, Span);
    }

    CheckedExprResult TypeChecker::checkExpr(const frontend::ast::Expr* Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use)
    {
        auto* Progress = Active->Progress;
        if (!Progress && !Active->SpreadSteps)
        {
            const ScopedValue Evaluation(Active->SpreadSteps, std::optional<std::uint64_t>{0U});
            return checkExprImpl(Expr, CurrentScope, ExpectedType, Use);
        }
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
        if (auto Nullable = checkNullableExpr(Expr, CurrentScope, ExpectedType))
        {
            return std::move(*Nullable);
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

        case frontend::ast::ExprKind::Await:
            return checkAwaitExpr(*frontend::ast::cast<frontend::ast::AwaitExpr>(Expr), CurrentScope);

        case frontend::ast::ExprKind::Tuple:
            return checkTupleLiteral(*frontend::ast::cast<frontend::ast::TupleExpr>(Expr), CurrentScope, ExpectedType);

        case frontend::ast::ExprKind::ArrayLiteral:
        case frontend::ast::ExprKind::ArrayRepeat:
        case frontend::ast::ExprKind::UnresolvedSpreadCollection:
        case frontend::ast::ExprKind::MapLiteral:
            INK_RETURN_IF(ExpectedType && Session.layoutTable().findNominalInfo(*ExpectedType), checkBuilderLiteral(*Expr, CurrentScope, *ExpectedType));
            INK_RETURN_IF(Expr->getKind() == frontend::ast::ExprKind::MapLiteral, errorExpr<core::DiagnosticKind::SemaMapLiteralNeedsExpectedType>(Expr->getSourceRange()));
            return checkArrayLiteral(*Expr, CurrentScope, ExpectedType);

        case frontend::ast::ExprKind::SubscriptOrGeneric:
            {
                const auto& Index = *frontend::ast::cast<frontend::ast::SubscriptOrGenericExpr>(Expr);
                INK_RETURN_IF(Use == ExprUse::AddressOf, checkIndexedExpr(Index, CurrentScope, checkExpr(Index.Target, CurrentScope, std::nullopt, Use)));
                return checkIndexedExpr(Index, CurrentScope);
            }

        case frontend::ast::ExprKind::Self:
            {
                INK_RETURN_IF(Active->InDelegationArgs, errorExpr<core::DiagnosticKind::SemaCtorDelegationUsesSelf>(Expr->getSourceRange()));
                if (Active->ClosureSelfCaptureIndex.has_value())
                {
                    const auto& EnvTy = Session.typeTable().get(Active->ClosureEnvType);
                    const auto& SelfField = EnvTy.ClosureCaptures[*Active->ClosureSelfCaptureIndex];
                    const auto* EnvRef = Active->Builder->buildSlotRef(Active->ClosureEnvSlot, Active->ClosureEnvType, hir::PlaceCategory::ConstPlace, Expr->getSourceRange());
                    const auto* FieldExpr = Active->Builder->buildFieldAccess(EnvRef, *Active->ClosureSelfCaptureIndex, SelfField.FieldType, hir::PlaceCategory::ConstPlace, hir::PackedAccess::Aligned, Expr->getSourceRange());
                    CheckedExprResult Out;
                    if (SelfField.IsRef)
                    {
                        const auto& RefInfo = Session.typeTable().get(SelfField.FieldType);
                        Out.Type = RefInfo.ElementType;
                        Out.Category = RefInfo.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                        Out.Payload = Active->Builder->buildDeref(FieldExpr, Out.Type, Out.Category, Expr->getSourceRange());
                    }
                    else
                    {
                        Out.Type = SelfField.FieldType;
                        Out.Category = hir::PlaceCategory::ConstPlace;
                        Out.Payload = FieldExpr;
                    }
                    return Out;
                }
                INK_RETURN_IF(!Active->ReceiverSlot.valid(), errorExpr<core::DiagnosticKind::SemaUndefinedSymbol>(Expr->getSourceRange(), "self"));
                const auto& Receiver = Session.typeTable().get(Active->ReceiverType);
                const bool Ref = Receiver.Kind == hir::SemTypeKind::Reference;
                const auto* Slot = Active->Builder->buildSlotRef(Active->ReceiverSlot, Active->ReceiverType, Ref ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace, Expr->getSourceRange());
                CheckedExprResult Out;
                Out.Type = Ref ? Receiver.ElementType : Active->ReceiverType;
                Out.Category = Receiver.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                Out.Payload = Ref ? Active->Builder->buildDeref(Slot, Out.Type, Out.Category, Expr->getSourceRange()) : Slot;
                return Out;
            }
        case frontend::ast::ExprKind::Lambda:
            return checkLambdaExpr(*frontend::ast::cast<frontend::ast::LambdaExpr>(Expr), CurrentScope, ExpectedType);
        case frontend::ast::ExprKind::Identifier:
        case frontend::ast::ExprKind::MemberAccess:
            {
                const bool FormingView = Active->IsComptimeOnly && ExpectedType && Session.typeTable().get(*ExpectedType).Kind == hir::SemTypeKind::Slice;
                const auto RefUse = FormingView ? ExprUse::AddressOf : Use;
                auto Ref = Expr->getKind() == frontend::ast::ExprKind::Identifier ? checkIdentifierExpr(*frontend::ast::cast<frontend::ast::IdentifierExpr>(Expr), CurrentScope, RefUse) : checkMemberAccessExpr(*frontend::ast::cast<frontend::ast::MemberAccessExpr>(Expr), CurrentScope, RefUse);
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

        case frontend::ast::ExprKind::New:
            return checkNewExpr(*frontend::ast::cast<frontend::ast::NewExpr>(Expr), CurrentScope);

        case frontend::ast::ExprKind::Call:
            return checkCallExpr(*frontend::ast::cast<frontend::ast::CallExpr>(Expr), CurrentScope, std::nullopt, ExpectedType);

        case frontend::ast::ExprKind::TypeTest:
            return checkTypeTestExpr(*frontend::ast::cast<frontend::ast::TypeTestExpr>(Expr), CurrentScope);

        case frontend::ast::ExprKind::SuperMember:
            return checkSuperMemberExpr(*frontend::ast::cast<frontend::ast::SuperMemberExpr>(Expr), Use);

        case frontend::ast::ExprKind::SuperCall:
            return checkSuperCallExpr(*frontend::ast::cast<frontend::ast::SuperCallExpr>(Expr), CurrentScope);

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
                    if (ExpectedType && Result.Type != *ExpectedType && ((Result.ConstValue && isNonNullMutablePointer(*Result.ConstValue)) || Session.typeTable().get(*ExpectedType).Kind == hir::SemTypeKind::Slice))
                    {
                        Result = finalizeUntypedOrConvert(std::move(Result), ExpectedType, Inner->getSourceRange());
                    }
                }
                INK_RETURN_IF(Result.isError() || Result.untyped() || Result.isNullPtr() || (Active->Progress && Active->Progress->TypeOnly), Result);
                INK_RETURN_IF(!requireConstant(Result, Inner->getSourceRange(), "non-constant expression"), Err);
                if (!Active->IsComptimeOnly && Use == ExprUse::Argument && !ExpectedType && isNonNullMutablePointer(*Result.ConstValue))
                {
                    // The selected parameter determines whether the address can become read-only.
                    Result.PendingMaterialization = Expr->getSourceRange();
                    return Result;
                }
                return readComptimeValue(*Result.ConstValue, Expr->getSourceRange(), MaterializeTargetKind::OwnedTargetSlot);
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
        const bool TypeOperand = Use == ExprUse::TypeOperand || Use == ExprUse::AddressOf;
        if (TypeOperand && Lookup->Kind == LookupOutcomeKind::NotFound && Session.typeTable().lookupBuiltin(NameStr).valid())
        {
            const auto Type = Types.resolveTypeExpr(&Expr, CurrentScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
            INK_RETURN_IF(Type == Err.Type, Err);
            return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeMetaType(Session.typeTable().builtinMetaType(), Type)), Expr.getSourceRange());
        }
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
        if (Lookup->Kind == LookupOutcomeKind::AmbiguousModuleAndSymbol)
        {
            const ModuleInterface* OwnerMod = Session.getModule(Active->OwnerModule);
            return errorExpr<core::DiagnosticKind::SemaImportAmbiguousModuleOrSymbol>(Expr.getSourceRange(), NameStr, OwnerMod != nullptr ? std::string(OwnerMod->canonicalPath()) : std::string{});
        }
        INK_RETURN_IF(Lookup->Kind == LookupOutcomeKind::ForbiddenInitHookRef, errorExpr<core::DiagnosticKind::SemaInitHookDirectReferenceForbidden>(Expr.getSourceRange(), NameStr));
        INK_RETURN_IF(Lookup->Kind == LookupOutcomeKind::HiddenInstanceMemberRequiresSelf, errorExpr<core::DiagnosticKind::SemaInstanceMemberRequiresSelf>(Expr.getSourceRange(), NameStr));
        INK_RETURN_IF(Active->ConstantMode == ConstantExprMode::AttributeArgument && Use == ExprUse::Callee && Lookup->Kind == LookupOutcomeKind::NotFound, Err);
        INK_RETURN_IF(Lookup->Kind == LookupOutcomeKind::BlockedOuterLocalCapture, errorExpr<core::DiagnosticKind::SemaBlockedOuterLocalCapture>(Expr.getSourceRange(), "local function or closure", NameStr, "outer runtime variable cannot be captured implicitly"));
        INK_RETURN_IF(Lookup->Kind != LookupOutcomeKind::Decls || Lookup->Decls.empty(), errorExpr<core::DiagnosticKind::SemaUndefinedSymbol>(Expr.getSourceRange(), NameStr));

        // Check if this refers to a function or overload set.
        const SemDeclHeader* FirstHdr = Session.findLoadedDeclHeader(Lookup->Decls.front());
        INK_RETURN_IF(FirstHdr == nullptr, Err);

        if ((Use == ExprUse::Callee || TypeOperand) && (FirstHdr->Kind == SemDeclKind::Struct || FirstHdr->Kind == SemDeclKind::Class || FirstHdr->Kind == SemDeclKind::Union || FirstHdr->Kind == SemDeclKind::Interface || FirstHdr->Kind == SemDeclKind::TypeAlias || (TypeOperand && FirstHdr->Kind == SemDeclKind::Enum)))
        {
            const auto Target = Types.resolveTypeExpr(&Expr, CurrentScope, {}, TypePositionKind::GeneralTypeExpr);
            INK_RETURN_IF(Target == Err.Type, Err);
            return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeMetaType(Session.typeTable().builtinMetaType(), Target)), Expr.getSourceRange());
        }
        INK_RETURN_IF(FirstHdr->Kind == SemDeclKind::Function || FirstHdr->Kind == SemDeclKind::GlobalVar || FirstHdr->Kind == SemDeclKind::StaticField || (Use == ExprUse::Callee && FirstHdr->Kind == SemDeclKind::BuiltinIntrinsic), checkResolvedReference(*FirstHdr, Lookup->Decls, Expr, Use));

        if (const auto Local = Active->ComptimeLocals.find(FirstHdr->Def); Local != Active->ComptimeLocals.end())
        {
            INK_RETURN_IF(!Local->second.Value, errorExpr<core::DiagnosticKind::SemaUseOfUninitializedVar>(Expr.getSourceRange(), NameStr));
            auto Value = readComptimeValue(*Local->second.Value, Expr.getSourceRange(), MaterializeTargetKind::ReadonlyShared);
            INK_RETURN_IF(Value.isError() || Active->IsComptimeOnly, Value);
            const auto* Var = Session.findVarDetail(FirstHdr->Def);
            INK_RETURN_IF(!Var || Var->Mutability != frontend::ast::MutabilityKind::Const, Value);
            // The snapshot has static lifetime, independent of the lexical
            // binding. Keep its place category even before overload selection
            // so a borrow or an array view never binds to a temporary copy.
            INK_RETURN_IF(!Layouts.computeLayout(Value.Type, Active->Source, Expr.getSourceRange()), Err);
            Value.Category = hir::PlaceCategory::ConstPlace;
            Value.Payload = Active->Builder->buildConstVal(*Value.ConstValue, Value.Type, Value.Category, Expr.getSourceRange());
            return Value;
        }

        // Check closure capture binding in lambda body.
        if (const auto CapIt = Active->ClosureCaptureFieldByDef.find(FirstHdr->Def); CapIt != Active->ClosureCaptureFieldByDef.end())
        {
            const auto& EnvTy = Session.typeTable().get(Active->ClosureEnvType);
            const auto& CapField = EnvTy.ClosureCaptures[CapIt->second];
            const auto* EnvRef = Active->Builder->buildSlotRef(Active->ClosureEnvSlot, Active->ClosureEnvType, hir::PlaceCategory::ConstPlace, Expr.getSourceRange());
            const auto* FieldExpr = Active->Builder->buildFieldAccess(EnvRef, CapIt->second, CapField.FieldType, hir::PlaceCategory::ConstPlace, hir::PackedAccess::Aligned, Expr.getSourceRange());
            CheckedExprResult Out;
            if (CapField.IsRef)
            {
                const auto& RefInfo = Session.typeTable().get(CapField.FieldType);
                Out.Type = RefInfo.ElementType;
                Out.Category = RefInfo.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                Out.Payload = Active->Builder->buildDeref(FieldExpr, Out.Type, Out.Category, Expr.getSourceRange());
            }
            else
            {
                Out.Type = CapField.FieldType;
                Out.Category = hir::PlaceCategory::ConstPlace;
                Out.Payload = FieldExpr;
            }
            return Out;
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
        if (Header.Kind == SemDeclKind::Function || Header.Kind == SemDeclKind::Method || Header.Kind == SemDeclKind::BuiltinIntrinsic)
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
            if (Use == ExprUse::AddressOf)
            {
                // A top-level comptime const has an addressable, immutable
                // snapshot. For a typed address inside a constant initializer
                // only its symbol is needed, so mutual references are legal.
                const auto* Detail = requireGlobalDeclType(Header.Def, Active->Source, Span);
                INK_RETURN_IF(!Detail, Err);
                if (!Detail->Type.valid() || !Active->Progress)
                {
                    INK_RETURN_IF(!evalComptimeConstDecl(Header.Def, Active->Source, Span), Err);
                    Detail = Session.findVarDetail(Header.Def);
                }
                INK_RETURN_IF(!Detail || !Detail->Type.valid(), Err);
                INK_RETURN_IF(Session.typeTable().requiresTargetLayout(Detail->Type) && !Layouts.computeLayout(Detail->Type, Active->Source, Span), Err);
                Out.Type = Detail->Type;
                Out.Category = hir::PlaceCategory::ConstPlace;
                Out.Payload = Active->Builder->buildGlobalRef(Header.Def, nullptr, Out.Type, Out.Category, Span);
                return Out;
            }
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
            INK_RETURN_IF(!Value, Err);
            const auto& Constant = Session.constValPool().get(*Value);
            const bool Composite = Constant.Kind == ComptimeValueKind::Aggregate || Constant.Kind == ComptimeValueKind::Union;
            const auto& Type = Session.typeTable().get(Constant.Type);
            const bool ArrayStorage = Type.Kind == hir::SemTypeKind::Array && Type.ArrayCount != 0U;
            if (Composite && !Active->IsComptimeOnly && (ArrayStorage || !isCopyConstructible(Constant.Type, Span)))
            {
                // A shared binding is still a place. Turning a noncopyable
                // aggregate into a fresh rvalue here would silently permit
                // transfer of the entire object. A projection or borrow may
                // instead read its materialized immutable storage.
                // A named array likewise needs stable storage when an
                // implicit slice conversion is selected after argument typing.
                Out.Type = Constant.Type;
                INK_RETURN_IF(!Layouts.computeLayout(Out.Type, Active->Source, Span), Err);
                const auto Pointer = Session.typeTable().internPointer(Out.Type, hir::Qualifier::Const);
                const auto Address = Session.constValPool().intern(ComptimeValue::makeGlobalAddr(Pointer, Header.Def, nullptr));
                INK_RETURN_IF(readComptimeValue(Address, Span, MaterializeTargetKind::ReadonlyShared).isError(), Err);
                Out.Category = hir::PlaceCategory::ConstPlace;
                Out.Payload = Active->Builder->buildGlobalRef(Header.Def, nullptr, Out.Type, Out.Category, Span);
                Out.ConstValue = Session.findMaterializedGlobalInit(Header.Def, nullptr);
                return Out;
            }
            return readComptimeValue(*Value, Span, MaterializeTargetKind::ReadonlyShared);
        }
        if (Active->IsComptimeOnly && Use != ExprUse::AddressOf && !(Active->Progress && Active->Progress->TypeOnly))
        {
            const auto* Attrs = Session.findDecodedHeaderAttrs(Header.Def);
            const auto Name = core::NamePool::instance().text(Header.Name);
            INK_RETURN_IF(Attrs && Attrs->IsLinkImport, errorExpr<core::DiagnosticKind::SemaComptimeLinkImportAccess>(Span, Name));
            return errorExpr<core::DiagnosticKind::SemaComptimeDisallowedGlobalOrRuntimeVarRead>(Span, Name);
        }
        const auto* Var = requireGlobalDeclType(Header.Def, Active->Source, Span);
        if (Var != nullptr && !Var->Type.valid() && Var->TypeSyntax == nullptr && Var->DefaultExprAst != nullptr)
        {
            hir::HirGlobalVar IgnoredVar;
            const hir::HirFuncBody* IgnoredDyn = nullptr;
            INK_RETURN_IF(!checkGlobalVarInit(Header.Def, IgnoredVar, IgnoredDyn), Err);
            Var = Session.findVarDetail(Header.Def);
        }
        else if (Var != nullptr && Var->TypeSyntax == nullptr && Var->Type.valid())
        {
            // A cached inferred type is produced by the initializer itself.
            Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::GlobalInitValue, Header.Def), Active->Source, Span);
        }
        // A failed declaration-type query has already diagnosed the root cause.
        INK_RETURN_IF(Var == nullptr, Err);
        if (!Var->Type.valid())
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
        const auto ResolveMetaTypeDecl = [&](const SemDeclHeader& DeclHdr, core::SourceRange Span) -> std::optional<hir::TypeId>
        {
            if (DeclHdr.Kind == SemDeclKind::TypeAlias)
            {
                return Types.resolveTypeAlias(DeclHdr.Def, nullptr, Active->Source, Span);
            }
            if (DeclHdr.Kind == SemDeclKind::Struct || DeclHdr.Kind == SemDeclKind::Class || DeclHdr.Kind == SemDeclKind::Union || DeclHdr.Kind == SemDeclKind::Enum || DeclHdr.Kind == SemDeclKind::Interface)
            {
                hir::TypeFlags InitFlags = DeclHdr.IsOpaqueFfi ? hir::TypeFlags::IsOpaqueFfi : hir::TypeFlags::None;
                if (DeclHdr.Kind == SemDeclKind::Interface)
                {
                    InitFlags |= hir::TypeFlags::IsInterface;
                }
                else if (DeclHdr.Kind == SemDeclKind::Class)
                {
                    InitFlags |= hir::TypeFlags::IsClass;
                }
                return Session.typeTable().internNominal(DeclHdr.Def, InitFlags);
            }
            return std::nullopt;
        };

        const auto CheckNominalTypeMember = [&](hir::TypeId Owner, core::SourceRange BaseSpan) -> std::optional<CheckedExprResult>
        {
            if (!Owner.valid())
            {
                return std::nullopt;
            }
            const auto Name = Expr.Member.identifier();
            const auto NameText = core::NamePool::instance().text(Name);
            if (Session.typeTable().get(Owner).Kind == hir::SemTypeKind::Pointer && Use == ExprUse::Callee && NameText == "fromAddr")
            {
                const auto Type = Session.constValPool().intern(ComptimeValue::makeMetaType(Session.typeTable().builtinMetaType(), Owner));
                return checkFieldOrMethod(buildConstantRvalue(Type, BaseSpan), Expr, Use);
            }

            VisibilityAccessContext Access{.FromModule = Active->OwnerModule};
            if (const auto* Ctx = Session.findLoadedDeclHeader(Active->OwnerDef))
            {
                Access.AccessHostType = Session.typeTable().findNominal(Ctx->OwnerDef).value_or(hir::TypeId{});
            }
            VisibilityChecker Visibility(Session);

            // Walk Owner and any direct base classes for static fields, enum variants, nested types, and qualified methods.
            std::vector<hir::DefId> StaticMethods;
            hir::DefId FirstPrivate;
            if (Session.typeTable().get(Owner).NominalDef.valid())
            {
                for (hir::TypeId Cur = Owner; Cur.valid();)
                {
                    const auto Def = Session.typeTable().get(Cur).NominalDef;
                    const auto* Members = Def.valid() ? Session.findExpandedContainer(Def, nullptr) : nullptr;
                    if (Members)
                    {
                        Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, Def), Active->Source, Expr.Member.Span);
                        const auto& Symbols = Session.nameResolver().scope(Members->ContainerScope).Symbols;
                        if (const auto It = Symbols.find(Name); It != Symbols.end() && !It->second.empty())
                        {
                            const auto* Member = Session.findLoadedDeclHeader(It->second.front().Def);
                            INK_RETURN_IF(!Member, Err);
                            if (const auto* Info = Session.layoutTable().findNominalInfo(Cur); Info && Info->MoveAssign.MethodDef == Member->Def)
                            {
                                return errorExpr<core::DiagnosticKind::SemaExplicitMoveAssignCall>(Expr.Member.Span);
                            }
                            if (Cur == Owner && Member->Kind == SemDeclKind::EnumVariant)
                            {
                                INK_RETURN_IF(!Types.resolveEnumVariant(*Member), Err);
                                const auto& Bits = Session.findEnumVariantDetail(Member->Def)->Discriminant;
                                const auto Tag = Types.enumTagType(*Session.findLoadedDeclHeader(Def));
                                const bool Signed = hir::isSignedIntegerType(Session.typeTable().get(Tag));
                                return buildConstantRvalue(Session.constValPool().intern(Signed ? ComptimeValue::makeSignedInt(Owner, Bits) : ComptimeValue::makeUnsignedInt(Owner, Bits)), Expr.getSourceRange());
                            }
                            if (Member->Kind == SemDeclKind::StaticField)
                            {
                                INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(Member->Def, Access, Active->Source, Expr.Member.Span), Err);
                                return checkResolvedReference(*Member, std::span(&Member->Def, 1U), Expr, Use);
                            }
                            if (Member->Kind == SemDeclKind::Method)
                            {
                                for (const auto& Entry : It->second)
                                {
                                    const auto* Cand = Session.findLoadedDeclHeader(Entry.Def);
                                    if (Cand && Cand->Kind == SemDeclKind::Method && Cand->IsStatic)
                                    {
                                        if (Visibility.canAccess(Entry.Def, Access))
                                        {
                                            StaticMethods.push_back(Entry.Def);
                                        }
                                        else if (!FirstPrivate.valid())
                                        {
                                            FirstPrivate = Entry.Def;
                                        }
                                    }
                                }
                            }
                            if (const auto NestedType = ResolveMetaTypeDecl(*Member, Expr.Member.Span))
                            {
                                INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(Member->Def, Access, Active->Source, Expr.Member.Span), Err);
                                INK_RETURN_IF(*NestedType == Err.Type, Err);
                                return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeMetaType(Session.typeTable().builtinMetaType(), *NestedType)), Expr.getSourceRange());
                            }
                        }
                    }
                    const auto* CurInfo = Session.layoutTable().findNominalInfo(Cur);
                    Cur = CurInfo ? CurInfo->DirectBaseType : hir::TypeId{};
                }
            }

            // Check visible extensions for static comptime const or type alias when not found in primary chain.
            if (StaticMethods.empty())
            {
                const auto ExtNonMethod = lookupExtendNonMethod(Owner, Name, Expr.Member.Span, &FirstPrivate);
                if (ExtNonMethod.size() > 1U)
                {
                    std::vector<core::DiagnosticRelatedInformation> Notes;
                    for (const hir::DefId Cand : ExtNonMethod)
                    {
                        if (const auto* CandHdr = Session.findLoadedDeclHeader(Cand))
                        {
                            const auto* CandMod = Session.getModule(ModuleId{Cand.ModuleIndex});
                            const std::string Desc = CandMod ? "from extension in module '" + std::string(CandMod->canonicalPath()) + "'" : "from extension";
                            Notes.push_back({core::DiagnosticRelatedKind::ConflictCandidate, CandHdr->Origin.Source, CandHdr->Origin.Span, {{core::DiagnosticArgumentName::FunctionName, std::string(NameText)}, {core::DiagnosticArgumentName::Description, Desc}}});
                        }
                    }
                    Session.diagEmitter().emitError<core::DiagnosticKind::SemaAmbiguousOverload>(Active->Source, Expr.Member.Span, Notes, NameText);
                    return Err;
                }
                if (ExtNonMethod.size() == 1U)
                {
                    const auto* ExtMember = Session.findLoadedDeclHeader(ExtNonMethod.front());
                    INK_RETURN_IF(!ExtMember, Err);
                    if (ExtMember->Kind == SemDeclKind::StaticField)
                    {
                        return checkResolvedReference(*ExtMember, std::span(&ExtMember->Def, 1U), Expr, Use);
                    }
                    if (const auto NestedType = ResolveMetaTypeDecl(*ExtMember, Expr.Member.Span))
                    {
                        INK_RETURN_IF(*NestedType == Err.Type, Err);
                        return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeMetaType(Session.typeTable().builtinMetaType(), *NestedType)), Expr.getSourceRange());
                    }
                }
            }

            // Gather extension static method layers (derived-to-base).
            auto ExtStaticLayers = lookupExtendMethodLayers(Owner, hir::PlaceCategory::MutablePlace, Name, Expr.Member.Span, true, &FirstPrivate);

            // For Type.method(...) in callee position, also gather eligible instance methods on Owner.
            std::vector<hir::DefId> InstanceMethods;
            std::vector<CheckedExprResult::OverloadSet> ExtInstanceLayers;
            if (Use == ExprUse::Callee)
            {
                const bool IsForbiddenLifecycle = NameText == protocolName(ProtocolMethod::Construct) || NameText == protocolName(ProtocolMethod::Init) || NameText == protocolName(ProtocolMethod::Deinit);
                if (IsForbiddenLifecycle)
                {
                    return errorExpr<core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse>(Expr.Member.Span, NameText, "qualified call", "lifecycle method cannot be called directly via type qualification");
                }
                if (Session.typeTable().get(Owner).NominalDef.valid())
                {
                    CheckedExprResult SyntheticBase;
                    SyntheticBase.Type = Owner;
                    SyntheticBase.Category = hir::PlaceCategory::MutablePlace;
                    auto Found = lookupInstanceMethods(SyntheticBase, Name, Expr.Member.Span, &FirstPrivate);
                    for (const auto Def : Found)
                    {
                        const auto* Detail = Session.findFunctionDetail(Def);
                        // For interface-qualified calls I.method(recv, ...), only default methods with bodies are callable.
                        if (hir::hasTypeFlag(Session.typeTable().get(Owner).Flags, hir::TypeFlags::IsInterface) && (!Detail || !Detail->HasBody))
                        {
                            continue;
                        }
                        InstanceMethods.push_back(Def);
                    }
                }
                ExtInstanceLayers = lookupExtendMethodLayers(Owner, hir::PlaceCategory::MutablePlace, Name, Expr.Member.Span, false, &FirstPrivate);
            }

            if (InstanceMethods.empty() && ExtInstanceLayers.empty())
            {
                if (!StaticMethods.empty())
                {
                    if (ExtStaticLayers.empty())
                    {
                        return checkResolvedReference(*Session.findLoadedDeclHeader(StaticMethods.front()), StaticMethods, Expr, Use);
                    }
                    CheckedExprResult Combined;
                    Combined.Payload = std::move(StaticMethods);
                    Combined.FallbackLayers = std::move(ExtStaticLayers);
                    return Combined;
                }
                if (!ExtStaticLayers.empty())
                {
                    if (ExtStaticLayers.size() == 1U)
                    {
                        return checkResolvedReference(*Session.findLoadedDeclHeader(ExtStaticLayers.front().front()), ExtStaticLayers.front(), Expr, Use);
                    }
                    CheckedExprResult Combined;
                    Combined.Payload = std::move(ExtStaticLayers.front());
                    ExtStaticLayers.erase(ExtStaticLayers.begin());
                    Combined.FallbackLayers = std::move(ExtStaticLayers);
                    return Combined;
                }
            }
            if (!InstanceMethods.empty() || !ExtInstanceLayers.empty())
            {
                CheckedExprResult Combined;
                CheckedExprResult::OverloadSet PrimaryLayer = std::move(StaticMethods);
                PrimaryLayer.insert(PrimaryLayer.end(), InstanceMethods.begin(), InstanceMethods.end());
                std::vector<CheckedExprResult::OverloadSet> ExtMerged;
                const std::size_t MaxExt = std::max(ExtStaticLayers.size(), ExtInstanceLayers.size());
                for (std::size_t L = 0U; L < MaxExt; ++L)
                {
                    CheckedExprResult::OverloadSet Layer;
                    if (L < ExtStaticLayers.size())
                    {
                        Layer.insert(Layer.end(), ExtStaticLayers[L].begin(), ExtStaticLayers[L].end());
                    }
                    if (L < ExtInstanceLayers.size())
                    {
                        Layer.insert(Layer.end(), ExtInstanceLayers[L].begin(), ExtInstanceLayers[L].end());
                    }
                    if (!Layer.empty())
                    {
                        ExtMerged.push_back(std::move(Layer));
                    }
                }
                if (PrimaryLayer.empty() && !ExtMerged.empty())
                {
                    PrimaryLayer = std::move(ExtMerged.front());
                    ExtMerged.erase(ExtMerged.begin());
                }
                Combined.Payload = std::move(PrimaryLayer);
                Combined.FallbackLayers = std::move(ExtMerged);
                Combined.QualifiedReceiverType = Owner;
                Combined.BypassVirtualDispatch = true;
                return Combined;
            }
            if (FirstPrivate.valid())
            {
                INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(FirstPrivate, Access, Active->Source, Expr.Member.Span), Err);
            }
            return errorExpr<core::DiagnosticKind::SemaMemberNotFound>(Expr.Member.Span, sema::formatTypeName(Session, Owner), NameText);
        };

        // An enum or static member may be needed during its owner's own
        // NominalInfoBuild. Resolve through the shell, never through the layout.
        if (const auto* Id = frontend::ast::dynCast<frontend::ast::IdentifierExpr>(Expr.Base); Id && Expr.AccessKind == frontend::ast::MemberAccessKind::Dot && Expr.Member.isIdentifier())
        {
            auto& Names = Session.nameResolver();
            const auto Root = Session.unwrapModuleLoad(Names.lookupUnqualified(CurrentScope, Id->Name, {}, Names.scope(CurrentScope).CurrentOrder));
            INK_RETURN_IF(!Root, Err);
            hir::TypeId Owner = Root->SelfType;
            if (Root->Kind == LookupOutcomeKind::Decls && Root->Decls.size() == 1U)
            {
                const auto Def = Root->Decls.front();
                const auto* Header = Session.findLoadedDeclHeader(Def);
                if (Header)
                {
                    if (const auto Resolved = ResolveMetaTypeDecl(*Header, Id->getSourceRange()))
                    {
                        INK_RETURN_IF(*Resolved == Err.Type, Err);
                        Owner = *Resolved;
                    }
                }
            }
            else if (Root->Kind == LookupOutcomeKind::NotFound)
            {
                const auto Builtin = Session.typeTable().lookupBuiltin(core::NamePool::instance().text(Id->Name));
                if (Builtin.valid())
                {
                    Owner = Builtin;
                }
            }
            if (auto Handled = CheckNominalTypeMember(Owner, Id->getSourceRange()))
            {
                return std::move(*Handled);
            }
        }

        // Module-qualified symbol access: mod.sym, a.b.sym, mod.Type, mod.Type.Member.
        if (const auto PathSegs = flattenQualifiedExprPath(&Expr); PathSegs.has_value())
        {
            const std::uint32_t UseOrder = Session.nameResolver().scope(CurrentScope).CurrentOrder;
            const auto Qual = Session.unwrapModuleLoad(Session.nameResolver().resolveQualifiedPath(CurrentScope, *PathSegs, {}, UseOrder, Active->Source, Expr.getSourceRange()));
            INK_RETURN_IF(!Qual, Err);
            INK_RETURN_IF(diagnoseQualifiedLookupFailure(Session, *Qual, *PathSegs, Active->Source, Expr.getSourceRange()), Err);
            if (Qual->Kind == LookupOutcomeKind::Decls && !Qual->Decls.empty())
            {
                if (Qual->ConsumedSegments == PathSegs->size())
                {
                    const SemDeclHeader* FirstHdr = Session.findLoadedDeclHeader(Qual->Decls.front());
                    INK_RETURN_IF(FirstHdr != nullptr && (FirstHdr->Kind == SemDeclKind::Function || FirstHdr->Kind == SemDeclKind::GlobalVar || (Use == ExprUse::Callee && FirstHdr->Kind == SemDeclKind::BuiltinIntrinsic)), checkResolvedReference(*FirstHdr, Qual->Decls, Expr, Use));
                    if (FirstHdr != nullptr)
                    {
                        if (const auto Resolved = ResolveMetaTypeDecl(*FirstHdr, Expr.getSourceRange()))
                        {
                            INK_RETURN_IF(*Resolved == Err.Type, Err);
                            return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeMetaType(Session.typeTable().builtinMetaType(), *Resolved)), Expr.getSourceRange());
                        }
                    }
                }
                else
                {
                    // Qualified module prefix ended at a declaration (e.g. mod.Type.Member or mod.global.field).
                    // Evaluate Expr.Base to resolve the declaration first, then resolve the trailing member.
                    auto Base = checkExpr(Expr.Base, CurrentScope, std::nullopt, Use == ExprUse::AddressOf ? Use : ExprUse::TypeOperand);
                    INK_RETURN_IF(Base.isError(), Err);
                    if (Expr.AccessKind == frontend::ast::MemberAccessKind::Dot && Expr.Member.isIdentifier() && Base.Type == Session.typeTable().builtinMetaType() && Base.ConstValue)
                    {
                        const hir::TypeId Owner = Session.constValPool().get(*Base.ConstValue).metaTypeValue();
                        if (auto Handled = CheckNominalTypeMember(Owner, Expr.Base->getSourceRange()))
                        {
                            return std::move(*Handled);
                        }
                    }
                    return checkFieldOrMethod(std::move(Base), Expr, Use);
                }
            }
            if (Qual->RootWasModuleNamespace)
            {
                const std::size_t MissingIdx = std::min(Qual->FailedSegmentIndex, PathSegs->size() - 1U);
                return errorExpr<core::DiagnosticKind::SemaUndefinedSymbol>(Expr.getSourceRange(), std::string(core::NamePool::instance().text((*PathSegs)[MissingIdx])));
            }
        }

        auto Base = checkExpr(Expr.Base, CurrentScope, std::nullopt, Use == ExprUse::AddressOf ? Use : ExprUse::Value);
        INK_RETURN_IF(Base.isError(), Err);
        if (Expr.AccessKind == frontend::ast::MemberAccessKind::Dot && Expr.Member.isIdentifier() && Base.Type == Session.typeTable().builtinMetaType() && Base.ConstValue)
        {
            const hir::TypeId Owner = Session.constValPool().get(*Base.ConstValue).metaTypeValue();
            if (auto Handled = CheckNominalTypeMember(Owner, Expr.Base->getSourceRange()))
            {
                return std::move(*Handled);
            }
        }
        return checkFieldOrMethod(std::move(Base), Expr, Use);
    }

    CheckedExprResult TypeChecker::buildAddressOfResult(CheckedExprResult Place, core::SourceRange Span, std::string_view RvalueMessage)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        INK_RETURN_IF(Place.isError(), Err);
        INK_RETURN_IF(Place.Category == hir::PlaceCategory::Rvalue || Place.expression() == nullptr, errorExpr<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Span, std::string(RvalueMessage)));
        INK_RETURN_IF(Place.expression()->isUnalignedPacked(), errorExpr<core::DiagnosticKind::SemaPackedUnalignedAccessForbidden>(Place.expression()->span(), formatTypeName(Session, Place.Type), "taking the address requires natural alignment"));
        const bool IsConstPtr = Place.Category == hir::PlaceCategory::ConstPlace;
        const hir::TypeId PtrTy = Session.typeTable().internPointer(Place.Type, IsConstPtr ? hir::Qualifier::Const : hir::Qualifier::Mut);
        CheckedExprResult Out;
        Out.Type = PtrTy;
        Out.Payload = Active->Builder->buildAddressOf(Place.expression(), PtrTy, Span);
        Out.ConstValue = tryFoldStaticAddress(Session, PtrTy, Place.expression(), Active->Source);
        if (Out.ConstValue && !Active->IsComptimeOnly && !(Active->Progress && Active->Progress->TypeOnly))
        {
            const auto& Address = Session.constValPool().get(*Out.ConstValue);
            const auto* Header = Session.findLoadedDeclHeader(Address.globalAddrValue().GlobalDef);
            if (Header && Header->IsComptime)
            {
                INK_RETURN_IF(!ValueMaterializer(Session).materializeToRuntimeConst(Address, PtrTy, MaterializeTargetKind::ReadonlyShared, Active->Source, Span), Err);
            }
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

        INK_RETURN_IF(Expr.Op == frontend::ast::UnaryOpKind::Delete, checkDeleteExpr(Expr, CurrentScope));

        using Unary = frontend::ast::UnaryOpKind;
        const bool Reference = Expr.Op == Unary::AddressOf || Expr.Op == Unary::ConstReference;
        const bool Const = Expr.Op == Unary::ConstReference || Expr.Op == Unary::ConstPointer;
        if (Reference || Const || Expr.Op == Unary::Deref)
        {
            auto& Table = Session.typeTable();
            CheckedExprResult Ptr = checkExpr(Expr.Operand, CurrentScope, std::nullopt, Expr.Op == Unary::AddressOf ? ExprUse::AddressOf : ExprUse::TypeOperand);
            INK_RETURN_IF(Ptr.isError(), Err);
            if (Ptr.Type == Table.builtinMetaType() && Ptr.ConstValue)
            {
                const auto Inner = Session.constValPool().get(*Ptr.ConstValue).metaTypeValue();
                INK_RETURN_IF(!Types.validateTypeForPosition(Inner, Reference ? TypePositionKind::ReferenceReferent : TypePositionKind::PointerPointee, true, Active->Source, Expr.Operand->getSourceRange()), Err);
                const auto Qualifier = Const ? hir::Qualifier::Const : hir::Qualifier::Mut;
                const auto Result = Reference ? Table.internReference(Inner, Qualifier) : Table.internPointer(Inner, Qualifier);
                return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeMetaType(Table.builtinMetaType(), Result)), Expr.getSourceRange());
            }
            INK_RETURN_IF(Const, errorExpr<core::DiagnosticKind::SemaTypePrefixOpRequiresType>(Expr.OpSpan, formatTypeName(Session, Ptr.Type)));
            INK_RETURN_IF(Reference, buildAddressOfResult(std::move(Ptr), Expr.getSourceRange(), "cannot take address of an rvalue"));
            if (Ptr.untyped() != nullptr)
            {
                Ptr = landUntypedToDefault(std::move(Ptr), Expr.Operand != nullptr ? Expr.Operand->getSourceRange() : Expr.getSourceRange());
                INK_RETURN_IF(Ptr.isError(), Err);
            }
            const hir::SemType& Info = Session.typeTable().get(Ptr.Type);
            INK_RETURN_IF(Ptr.expression() && Session.layoutTable().findNominalInfo(Ptr.Type), checkUnaryProtocol(Expr.Op, Ptr, Expr.getSourceRange()));
            INK_RETURN_IF(Ptr.expression() == nullptr || Info.Kind != hir::SemTypeKind::Pointer, errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Expr.getSourceRange(), sema::formatTypeName(Session, Ptr.Type), "dereferenced"));
            INK_RETURN_IF(hir::hasTypeFlag(Table.get(Info.ElementType).Flags, hir::TypeFlags::IsOpaqueFfi), errorExpr<core::DiagnosticKind::SemaOpaqueTypeByValue>(Expr.OpSpan, formatTypeName(Session, Info.ElementType), "dereference"));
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
        INK_RETURN_IF(!unaryProtocol(Expr.Op).empty() && Operand.expression() && Session.layoutTable().findNominalInfo(Operand.Type), checkUnaryProtocol(Expr.Op, Operand, Expr.getSourceRange()));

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
            if (Out.ConstValue && !Active->IsComptimeOnly && HirOp == hir::HirUnaryOpKind::Negate && hir::isSignedIntegerType(Info) && !Session.constValPool().get(*Operand.ConstValue).intValue().checkedNegateSigned())
            {
                Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnConstantOverflow>(Active->Source, Expr.OpSpan, formatTypeName(Session, Out.Type));
            }
        }
        static_cast<void>(ExpectedType);
        return Out;
    }

    bool TypeChecker::checkArithmeticOperand(frontend::ast::BinaryOpKind Op, hir::TypeId Type, core::SourceRange OpSpan)
    {
        const hir::SemType& TyInfo = Session.typeTable().get(Type);
        INK_RETURN_IF(TyInfo.Kind == hir::SemTypeKind::String && Op == frontend::ast::BinaryOpKind::Add, true);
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
        foldBinaryConst(Session, Expr.Op, Lhs, Rhs, Expr.OpSpan, Out, !Active->IsComptimeOnly);
        return Out;
    }

    CheckedExprResult TypeChecker::checkBinaryExpr(const frontend::ast::BinaryExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        const auto Domain = binaryOpDomain(Expr.Op);
        const bool Contains = Expr.Op == frontend::ast::BinaryOpKind::In || Expr.Op == frontend::ast::BinaryOpKind::NotIn;
        INK_RETURN_IF(Domain == BinaryOpDomain::Unsupported && !Contains, errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, std::string(frontend::ast::binaryOpKindName(Expr.Op)), "unsupported operand domain"));
        if (Domain == BinaryOpDomain::Logical)
        {
            const auto Lhs = checkBoolExpr(Expr.Left, CurrentScope);
            const bool IsOr = Expr.Op == frontend::ast::BinaryOpKind::LogicalOr;
            const bool ShortCircuit = Lhs.ConstValue && Session.constValPool().get(*Lhs.ConstValue).boolValue() == IsOr;
            // Inline comptime expressions do not normally own a declaration
            // query frame. A skipped operand still needs a type-only context
            // for field reads, subscripts and nested comptime expressions.
            std::optional<ConstProgress> Scratch;
            std::optional<ScopedValue<ConstProgress*>> Progress;
            std::optional<ScopedValue<bool>> SkipValue;
            if (ShortCircuit && Active->IsComptimeOnly)
            {
                if (!Active->Progress)
                {
                    Progress.emplace(Active->Progress, &Scratch.emplace());
                }
                SkipValue.emplace(Active->Progress->TypeOnly, true);
            }
            const ScopedValue SkipSpread(Active->SkipSpreadExpansion, Active->SkipSpreadExpansion || ShortCircuit);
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
        if (Contains)
        {
            CheckedExprResult Argument;
            INK_RETURN_IF(!probeArgument({.Value = Expr.Left, .Span = Expr.Left->getSourceRange()}, CurrentScope, Argument), Err);
            auto Receiver = checkExpr(Expr.Right, CurrentScope);
            INK_RETURN_IF(Receiver.isError(), Err);
            return checkBinaryProtocol(Expr, std::move(Argument), std::move(Receiver), CurrentScope);
        }
        CheckedExprResult Lhs = checkExpr(Expr.Left, CurrentScope, std::nullopt, OperandUse);
        const bool EnumEquality = Lhs.expression() && isEnumEquality(Session, Expr.Op, Session.typeTable().get(Lhs.Type));
        const bool Operator = Lhs.expression() && !EnumEquality && Session.layoutTable().findNominalInfo(Lhs.Type);
        if (Operator)
        {
            CheckedExprResult Argument;
            INK_RETURN_IF(!probeArgument({.Value = Expr.Right, .Span = Expr.Right->getSourceRange()}, CurrentScope, Argument), Err);
            return checkBinaryProtocol(Expr, std::move(Lhs), std::move(Argument), CurrentScope);
        }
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

        // Handle pointer equality/comparison with *T vs *const T and polymorphic pointer equality.
        if (Domain == BinaryOpDomain::Comparison && Lhs.Type != Rhs.Type)
        {
            const hir::SemType& LI = Session.typeTable().get(Lhs.Type);
            const hir::SemType& RI = Session.typeTable().get(Rhs.Type);
            if (LI.Kind == hir::SemTypeKind::Pointer && RI.Kind == hir::SemTypeKind::Pointer)
            {
                if (LI.ElementType == RI.ElementType)
                {
                    const auto ConstPtr = LI.IsConstQual ? Lhs.Type : Rhs.Type;
                    Lhs = finalizeUntypedOrConvert(std::move(Lhs), ConstPtr, Expr.Left->getSourceRange());
                    Rhs = finalizeUntypedOrConvert(std::move(Rhs), ConstPtr, Expr.Right->getSourceRange());
                    INK_RETURN_IF(Lhs.isError() || Rhs.isError(), Err);
                }
                else if (IsEquality)
                {
                    const auto Qual = (LI.IsConstQual || RI.IsConstQual) ? hir::Qualifier::Const : hir::Qualifier::Mut;
                    if (ConversionChecker::polymorphicUpcastKind(Session, LI.ElementType, RI.ElementType).has_value())
                    {
                        const auto Common = Session.typeTable().internPointer(RI.ElementType, Qual);
                        Lhs = finalizeUntypedOrConvert(std::move(Lhs), Common, Expr.Left->getSourceRange());
                        Rhs = finalizeUntypedOrConvert(std::move(Rhs), Common, Expr.Right->getSourceRange());
                        INK_RETURN_IF(Lhs.isError() || Rhs.isError(), Err);
                    }
                    else if (ConversionChecker::polymorphicUpcastKind(Session, RI.ElementType, LI.ElementType).has_value())
                    {
                        const auto Common = Session.typeTable().internPointer(LI.ElementType, Qual);
                        Lhs = finalizeUntypedOrConvert(std::move(Lhs), Common, Expr.Left->getSourceRange());
                        Rhs = finalizeUntypedOrConvert(std::move(Rhs), Common, Expr.Right->getSourceRange());
                        INK_RETURN_IF(Lhs.isError() || Rhs.isError(), Err);
                    }
                }
            }
            else if (IsEquality && LI.ElementType == RI.ElementType && (LI.Kind == hir::SemTypeKind::Slice || RI.Kind == hir::SemTypeKind::Slice))
            {
                // Preserve the original slice places until both operands have
                // been located. A qualifier conversion must not load them early.
                INK_RETURN_IF(LI.Kind == hir::SemTypeKind::Slice && RI.Kind == hir::SemTypeKind::Slice, lowerSequenceOperation(Expr, std::move(Lhs), std::move(Rhs)));
                if (LI.Kind == hir::SemTypeKind::Array)
                {
                    Lhs = finalizeUntypedOrConvert(std::move(Lhs), Rhs.Type, Expr.Left->getSourceRange());
                }
                else if (RI.Kind == hir::SemTypeKind::Array)
                {
                    Rhs = finalizeUntypedOrConvert(std::move(Rhs), Lhs.Type, Expr.Right->getSourceRange());
                }
                INK_RETURN_IF(Lhs.isError() || Rhs.isError(), Err);
            }
        }

        INK_RETURN_IF(Lhs.Type != Rhs.Type, errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Expr.getSourceRange(), sema::formatTypeName(Session, Lhs.Type), sema::formatTypeName(Session, Rhs.Type)));

        const hir::SemType& TyInfo = Session.typeTable().get(Lhs.Type);
        if (Domain == BinaryOpDomain::Comparison)
        {
            INK_RETURN_IF(IsEquality && (TyInfo.Kind == hir::SemTypeKind::Tuple || TyInfo.Kind == hir::SemTypeKind::Array || TyInfo.Kind == hir::SemTypeKind::Slice), lowerSequenceOperation(Expr, std::move(Lhs), std::move(Rhs)));
            INK_RETURN_IF(!EnumEquality && !supportsComparison(TyInfo, isOrderingOp(Expr.Op), Session.typeTable()), errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, "comparison", "operands cannot be compared"));
            CheckedExprResult Out;
            Out.Type = Session.typeTable().builtinBool();
            Out.Payload = Active->Builder->buildBinaryArith(mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Out.Type, Expr.getSourceRange());
            foldBinaryConst(Session, Expr.Op, Lhs, Rhs, Expr.OpSpan, Out, !Active->IsComptimeOnly);
            INK_RETURN_IF(!Out.ConstValue && TyInfo.Kind == hir::SemTypeKind::String, lowerSequenceOperation(Expr, std::move(Lhs), std::move(Rhs)));
            return Out;
        }

        INK_RETURN_IF(!checkArithmeticOperand(Expr.Op, Lhs.Type, Expr.OpSpan), Err);

        CheckedExprResult Out;
        Out.Type = Lhs.Type;
        Out.Payload = Active->Builder->buildBinaryArith(mapBinaryOp(Expr.Op), Lhs.expression(), Rhs.expression(), Out.Type, Expr.getSourceRange());
        foldBinaryConst(Session, Expr.Op, Lhs, Rhs, Expr.OpSpan, Out, !Active->IsComptimeOnly);
        INK_RETURN_IF(Out.ConstValue && TyInfo.Kind == hir::SemTypeKind::String, buildConstantRvalue(*Out.ConstValue, Expr.getSourceRange()));
        INK_RETURN_IF(TyInfo.Kind == hir::SemTypeKind::String, lowerSequenceOperation(Expr, std::move(Lhs), std::move(Rhs)));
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

        // A skipped arm still contributes its type and HIR, but does not
        // consume the selected arm's budget for expanding constant arrays.
        bool Skipped = Active->SkipSpreadExpansion;
        const auto CheckArm = [&](const frontend::ast::Expr* Arm, bool Inactive)
        {
            const ScopedValue SkipSpread(Active->SkipSpreadExpansion, Skipped || Inactive);
            Arms.push_back(checkExpr(Arm, CurrentScope, ExpectedType, Use));
            ArmSpans.push_back(Arm->getSourceRange());
        };
        INK_RETURN_IF(!CheckCond(Expr.Condition, Expr.getSourceRange()), Err);
        CheckArm(Expr.ThenExpr, Conds.back().ConstBool == false);
        Skipped |= Conds.back().ConstBool == true;
        for (const auto& Elif : Expr.ElifBranches)
        {
            const ScopedValue SkipSpread(Active->SkipSpreadExpansion, Skipped);
            INK_RETURN_IF(!CheckCond(Elif.Condition, Elif.Span), Err);
            CheckArm(Elif.ThenExpr, Conds.back().ConstBool == false);
            Skipped |= Conds.back().ConstBool == true;
        }
        CheckArm(Expr.ElseExpr, false);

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
            if (!SelectsPlace && !Arms[I].IsDivergent && Arms[I].Category != hir::PlaceCategory::Rvalue)
            {
                // A mixed place/value conditional produces a fresh owner.
                // Keep the copy inside its arm so the unchosen path neither
                // reads nor duplicates any part of the source object.
                const auto* Owned = initializeOwnedValue(Arms[I], ArmSpans[I]);
                INK_RETURN_IF(!Owned, Err);
                Arms[I].Payload = Owned;
                Arms[I].Category = hir::PlaceCategory::Rvalue;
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
            const bool Unaligned = SelectsPlace && ((!Arms[Idx].IsDivergent && Arms[Idx].expression()->isUnalignedPacked()) || (!Acc.IsDivergent && Acc.expression()->isUnalignedPacked()));
            Combined.Payload = Active->Builder->buildConditional(Conds[Idx].HirCond, Arms[Idx].expression(), Acc.expression(), Unified, OutCategory, Unaligned ? hir::PackedAccess::UnalignedPacked : hir::PackedAccess::Aligned, Conds[Idx].Span);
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
            return readComptimeValue(*Converted.ConstValue, *Pending, MaterializeTargetKind::OwnedTargetSlot);
        }
        const hir::TypeId SrcType = Value.Type;
        const hir::PlaceCategory SrcCategory = Value.Category;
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
            const auto* Operand = Value.expression();
            if (*Cast == hir::HirCastKind::EraseClosureToFuncValue)
            {
                const auto& ClosureInfo = Session.typeTable().get(SrcType);
                const auto* ClosureHdr = ClosureInfo.NominalDef.valid() ? Session.findLoadedDeclHeader(ClosureInfo.NominalDef) : nullptr;
                if (ClosureHdr && ClosureHdr->IsAsync && !ClosureInfo.ClosureCaptures.empty() && !isCopyConstructible(SrcType, Span))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaAsyncClosureNotCopyable>(Active->Source, Span, "erasing to function value", "all captured values of an async closure must be copy-constructible");
                    return CheckedExprResult::error(Session.typeTable().builtinError());
                }
                if (SrcCategory != hir::PlaceCategory::Rvalue && !isCopyConstructible(SrcType, Span))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaNotCopyConstructible>(Active->Source, Span, formatTypeName(Session, SrcType));
                    return CheckedExprResult::error(Session.typeTable().builtinError());
                }
            }
            if (*Cast == hir::HirCastKind::ClassValueSliceCopy)
            {
                if (!isCopyConstructible(Target, Span))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaNotCopyConstructible>(Active->Source, Span, formatTypeName(Session, Target));
                    return CheckedExprResult::error(Session.typeTable().builtinError());
                }
            }
            if (*Cast == hir::HirCastKind::ArrayToSliceView && Operand && Operand->category() == hir::PlaceCategory::Rvalue && !Active->IsComptimeOnly && !hir::hasTypeFlag(Session.typeTable().get(SrcType).Flags, hir::TypeFlags::HasTrivialDrop))
            {
                // A view does not own the backing array. Keep the original
                // array alive until the full expression's temporary cleanup.
                CheckedExprResult Array;
                Array.Type = SrcType;
                Array.Payload = Operand;
                const auto Ref = Session.typeTable().internReference(SrcType, hir::Qualifier::Const);
                const auto* Bound = bindReference(Array, Ref, ReferenceUse::Argument, Span);
                INK_RETURN_IF(!Bound, CheckedExprResult::error(Session.typeTable().builtinError()));
                Operand = hir::cast<hir::HirBindRefExpr>(Bound)->TargetPlace;
            }
            const hir::TypeId TestedTarget = (*Cast == hir::HirCastKind::DynamicCastPtr && Session.typeTable().get(Target).Kind == hir::SemTypeKind::Pointer) ? Session.typeTable().get(Target).ElementType : hir::TypeId{};
            Value.Payload = Active->Builder->buildCast(*Cast, Operand, Target, Span, TestedTarget);
            if (*Cast == hir::HirCastKind::ArrayToSliceView)
            {
                const auto Count = Session.typeTable().get(SrcType).ArrayCount;
                if (const auto* Global = hir::dynCast<hir::HirGlobalRefExpr>(Operand))
                {
                    Value.ConstValue = Session.constValPool().intern(ComptimeValue::makeGlobalSlice(Target, Global->GlobalDef, Global->HostInstance, Count));
                }
                else if (Count == 0U && SrcConst)
                {
                    Value.ConstValue = Session.constValPool().intern(ComptimeValue::makeGlobalSlice(Target, {}, nullptr, 0U));
                }
                else if (Active->IsComptimeOnly)
                {
                    return errorExpr<core::DiagnosticKind::SemaMaterializeNonStaticBorrow>(Span);
                }
            }
            else if (SrcConst.has_value())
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

    CheckedExprResult TypeChecker::checkTypeTestExpr(const frontend::ast::TypeTestExpr& Expr, ScopeId CurrentScope)
    {
        auto& Table = Session.typeTable();
        const auto Err = CheckedExprResult::error(Table.builtinError());
        const auto Span = Expr.getSourceRange();
        const auto BoolTy = Table.builtinBool();

        auto Lhs = checkExpr(Expr.Value, CurrentScope, std::nullopt, ExprUse::TypeOperand);
        INK_RETURN_IF(Lhs.isError(), Err);

        const auto TargetType = Types.resolveTypeNode(Expr.TargetType, CurrentScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, Active->IsComptimeOnly || Lhs.Type == Table.builtinMetaType());
        INK_RETURN_IF(TargetType == Err.Type, Err);

        // Compile-time type value test: T is U.
        if (Lhs.Type == Table.builtinMetaType() && Lhs.ConstValue)
        {
            const hir::TypeId T = Session.constValPool().get(*Lhs.ConstValue).metaTypeValue();
            const hir::TypeId U = TargetType;
            const bool UClass = hir::hasTypeFlag(Table.get(U).Flags, hir::TypeFlags::IsClass);
            const bool UIface = hir::hasTypeFlag(Table.get(U).Flags, hir::TypeFlags::IsInterface);
            bool Match = (T == U) || (UClass && ConversionChecker::isDerivedClassOf(Session, T, U)) || (UIface && ConversionChecker::implementsInterface(Session, T, U));
            if (Expr.Negated)
            {
                Match = !Match;
            }
            return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeBool(BoolTy, Match)), Span);
        }

        // Runtime value test: expr is TargetType / expr !is TargetType.
        INK_RETURN_IF(Lhs.isNullPtr(), errorExpr<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Expr.Value->getSourceRange()));
        Lhs = landUntypedToDefault(std::move(Lhs), Expr.Value->getSourceRange());
        INK_RETURN_IF(Lhs.isError() || !Lhs.expression(), Err);

        const auto& DstInfo = Table.get(TargetType);
        if (DstInfo.Kind == hir::SemTypeKind::Reference || DstInfo.Kind == hir::SemTypeKind::Void)
        {
            return errorExpr<core::DiagnosticKind::SemaInvalidCastForm>(Expr.TargetType->getSourceRange(), Expr.Negated ? "!is" : "is", formatTypeName(Session, TargetType));
        }

        const auto& SrcInfo = Table.get(Lhs.Type);
        hir::TypeId SrcElem = Lhs.Type;
        hir::TypeId DstElem = TargetType;
        const hir::HirExpr* Operand = Lhs.expression();

        if (SrcInfo.Kind == hir::SemTypeKind::Pointer)
        {
            if (DstInfo.Kind != hir::SemTypeKind::Pointer || (SrcInfo.IsConstQual && !DstInfo.IsConstQual))
            {
                return errorExpr<core::DiagnosticKind::SemaIllegalCastConversion>(Span, formatTypeName(Session, Lhs.Type), formatTypeName(Session, TargetType), Expr.Negated ? "!is" : "is");
            }
            SrcElem = SrcInfo.ElementType;
            DstElem = DstInfo.ElementType;
        }
        else
        {
            if (DstInfo.Kind == hir::SemTypeKind::Pointer)
            {
                return errorExpr<core::DiagnosticKind::SemaIllegalCastConversion>(Span, formatTypeName(Session, Lhs.Type), formatTypeName(Session, TargetType), Expr.Negated ? "!is" : "is");
            }
            // For class or interface places, pass a const reference to avoid value copying.
            const bool IsPoly = hir::hasTypeFlag(SrcInfo.Flags, hir::TypeFlags::IsClass | hir::TypeFlags::IsInterface);
            if (IsPoly && Lhs.Category != hir::PlaceCategory::Rvalue)
            {
                const auto ConstRef = Table.internReference(Lhs.Type, hir::Qualifier::Const);
                Operand = Active->Builder->buildBindRef(Lhs.expression(), hir::Qualifier::Const, ConstRef, Lhs.expression()->span());
            }
        }

        const auto Reach = ConversionChecker::checkDynamicRelation(Session, SrcElem, DstElem);
        if (Reach == DynamicReachability::Unreachable)
        {
            return errorExpr<core::DiagnosticKind::SemaUnreachableDynCastOrIs>(Span, formatTypeName(Session, Lhs.Type), formatTypeName(Session, TargetType));
        }
        if (Reach == DynamicReachability::AlwaysTrue)
        {
            Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnAlwaysTrueDynCast>(Active->Source, Span, formatTypeName(Session, Lhs.Type), formatTypeName(Session, TargetType));
        }

        const hir::HirExpr* ResultExpr = Active->Builder->buildCast(hir::HirCastKind::DynamicTypeTestIs, Operand, BoolTy, Span, DstElem);
        if (Expr.Negated)
        {
            ResultExpr = Active->Builder->buildUnaryArith(hir::HirUnaryOpKind::LogicalNot, ResultExpr, BoolTy, Span);
        }
        CheckedExprResult Out;
        Out.Type = BoolTy;
        Out.Payload = ResultExpr;
        return Out;
    }

    CheckedExprResult TypeChecker::checkSuperCallExpr(const frontend::ast::SuperCallExpr& Expr, ScopeId CurrentScope)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        const auto Span = Expr.getSourceRange();
        const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef);
        if (!Owner || Owner->Kind != SemDeclKind::Constructor || !Active->ReceiverSlot.valid())
        {
            return errorExpr<core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse>(Span, "super", "expression", "'super(...)' can only appear as the first statement of a derived class constructor");
        }
        const auto SelfType = Session.typeTable().get(Active->ReceiverType).ElementType;
        const auto* Info = Session.layoutTable().findNominalInfo(SelfType);
        if (!Info || !Info->DirectBaseType.valid())
        {
            return errorExpr<core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse>(Span, "super", "constructor", "type has no direct base class");
        }
        if (Active->SuperCall != &Expr)
        {
            return errorExpr<core::DiagnosticKind::SemaCtorDelegationNotFirstStmt>(Span);
        }
        const ScopedValue Guard(Active->InDelegationArgs, true);
        return checkAggregateConstruction(Info->DirectBaseType, Expr.Args, CurrentScope, Span, false, nullptr, true);
    }

    CheckedExprResult TypeChecker::checkSuperMemberExpr(const frontend::ast::SuperMemberExpr& Expr, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        const auto Span = Expr.getSourceRange();
        INK_RETURN_IF(Active->InDelegationArgs, errorExpr<core::DiagnosticKind::SemaCtorDelegationUsesSelf>(Span));
        if (!Active->ReceiverSlot.valid() && !Active->ClosureSelfCaptureIndex.has_value())
        {
            return errorExpr<core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse>(Span, "super", "method", "'super' is only allowed inside an instance method of a derived class");
        }
        const auto& RecvTypeInfo = Session.typeTable().get(Active->ReceiverType);
        const hir::TypeId SelfElem = RecvTypeInfo.Kind == hir::SemTypeKind::Reference ? RecvTypeInfo.ElementType : Active->ReceiverType;
        const auto* SelfInfo = Session.layoutTable().findNominalInfo(SelfElem);
        if (!SelfInfo || !SelfInfo->DirectBaseType.valid() || !hir::hasTypeFlag(Session.typeTable().get(SelfElem).Flags, hir::TypeFlags::IsClass))
        {
            return errorExpr<core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse>(Span, "super", "method", "enclosing type has no direct base class");
        }
        const hir::TypeId BaseType = SelfInfo->DirectBaseType;
        const auto Name = Expr.Member.isIdentifier() ? Expr.Member.identifier() : core::NAME_None;
        const auto Text = core::NamePool::instance().text(Name);
        if (Text == protocolName(ProtocolMethod::Construct) || Text == protocolName(ProtocolMethod::Init) || Text == protocolName(ProtocolMethod::Deinit))
        {
            return errorExpr<core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse>(Expr.Member.Span, Text, "super", "lifecycle method cannot be called via 'super'");
        }

        // Build base receiver expression (static view of BaseType without virtual dispatch).
        const bool IsConstSelf = RecvTypeInfo.Kind == hir::SemTypeKind::Reference ? RecvTypeInfo.IsConstQual : true;
        const auto BaseRefType = Session.typeTable().internReference(BaseType, IsConstSelf ? hir::Qualifier::Const : hir::Qualifier::Mut);
        const hir::HirExpr* SelfRefExpr = nullptr;
        if (Active->ClosureSelfCaptureIndex.has_value())
        {
            const auto& EnvTy = Session.typeTable().get(Active->ClosureEnvType);
            const auto& SelfField = EnvTy.ClosureCaptures[*Active->ClosureSelfCaptureIndex];
            const auto* EnvRef = Active->Builder->buildSlotRef(Active->ClosureEnvSlot, Active->ClosureEnvType, hir::PlaceCategory::ConstPlace, Span);
            const auto* FieldExpr = Active->Builder->buildFieldAccess(EnvRef, *Active->ClosureSelfCaptureIndex, SelfField.FieldType, hir::PlaceCategory::ConstPlace, hir::PackedAccess::Aligned, Span);
            SelfRefExpr = SelfField.IsRef ? FieldExpr : Active->Builder->buildBindRef(FieldExpr, hir::Qualifier::Const, Session.typeTable().internReference(SelfElem, hir::Qualifier::Const), Span);
        }
        else
        {
            SelfRefExpr = Active->Builder->buildSlotRef(Active->ReceiverSlot, Active->ReceiverType, hir::PlaceCategory::ConstPlace, Span);
        }
        const auto* BaseRef = Active->Builder->buildCast(hir::HirCastKind::ClassPtrOrRefUpcast, SelfRefExpr, BaseRefType, Span);
        const auto BaseCat = IsConstSelf ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
        const auto* BasePlace = Active->Builder->buildDeref(BaseRef, BaseType, BaseCat, Span);

        // Check for inherited field on BaseType first.
        const auto* BaseInfo = Session.layoutTable().findNominalInfo(BaseType);
        INK_RETURN_IF(!BaseInfo, Err);
        VisibilityAccessContext Access{.FromModule = Active->OwnerModule};
        if (const auto* Ctx = Session.findLoadedDeclHeader(Active->OwnerDef))
        {
            Access.AccessHostType = Session.typeTable().findNominal(Ctx->OwnerDef).value_or(hir::TypeId{});
        }
        VisibilityChecker Visibility(Session);
        if (const auto Field = std::ranges::find(BaseInfo->Fields, Name, &hir::FieldMeta::Name); Field != BaseInfo->Fields.end())
        {
            INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(Field->FieldDef, Access, Active->Source, Expr.Member.Span), Err);
            const auto Index = static_cast<std::uint32_t>(Field - BaseInfo->Fields.begin());
            CheckedExprResult Out;
            Out.Type = Field->FieldType;
            Out.Category = (Field->IsConst || (BaseCat == hir::PlaceCategory::ConstPlace && !Field->IsMutableAttr)) ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
            Out.Payload = Active->Builder->buildFieldAccess(BasePlace, Index, Out.Type, Out.Category, hir::PackedAccess::Aligned, Span);
            if (Field->IsRef)
            {
                const auto& Ref = Session.typeTable().get(Out.Type);
                Out.Type = Ref.ElementType;
                Out.Category = Ref.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                Out.Payload = Active->Builder->buildDeref(Out.expression(), Out.Type, Out.Category, Span);
            }
            return Out;
        }

        // Reject static members accessed via super.member.
        for (hir::TypeId Cur = BaseType; Cur.valid();)
        {
            const auto Def = Session.typeTable().get(Cur).NominalDef;
            const auto* Members = Def.valid() ? Session.findExpandedContainer(Def, nullptr) : nullptr;
            if (Members)
            {
                const auto& Syms = Session.nameResolver().scope(Members->ContainerScope).Symbols;
                if (const auto It = Syms.find(Name); It != Syms.end() && !It->second.empty())
                {
                    const auto* Hdr = Session.findLoadedDeclHeader(It->second.front().Def);
                    if (Hdr && (Hdr->IsStatic || Hdr->Kind == SemDeclKind::StaticField))
                    {
                        return errorExpr<core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse>(Expr.Member.Span, Text, "super", "cannot access static member via 'super'");
                    }
                }
            }
            const auto* CurInfo = Session.layoutTable().findNominalInfo(Cur);
            Cur = CurInfo ? CurInfo->DirectBaseType : hir::TypeId{};
        }

        INK_RETURN_IF(Use != ExprUse::Callee, errorExpr<core::DiagnosticKind::SemaMemberNotFound>(Expr.Member.Span, formatTypeName(Session, BaseType), Text));
        CheckedExprResult BaseObj;
        BaseObj.Type = BaseType;
        BaseObj.Category = BaseCat;
        BaseObj.Payload = BasePlace;
        hir::DefId HiddenPrivate;
        auto Candidates = lookupInstanceMethods(BaseObj, Name, Span, &HiddenPrivate);
        if (Candidates.empty() && HiddenPrivate.valid())
        {
            INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(HiddenPrivate, Access, Active->Source, Expr.Member.Span), Err);
        }
        INK_RETURN_IF(Candidates.empty(), errorExpr<core::DiagnosticKind::SemaMemberNotFound>(Expr.Member.Span, formatTypeName(Session, BaseType), Text));
        CheckedExprResult Method;
        Method.Payload = std::move(Candidates);
        Method.Receiver = BasePlace;
        Method.BypassVirtualDispatch = true;
        return Method;
    }
} // namespace ink::sema
