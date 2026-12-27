#include "ink/sema/check/type_checker.h"
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/type_resolver.h"

#include <array>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    namespace
    {
        using hir::SemTypeKind;
        using hir::TypeFlags;
        using hir::TypeId;
        using enum ProtocolOpKind;

        // A union transfer moves the active storage as a whole. Its fields
        // need not themselves implement assignment, but none may bind a
        // reference or introduce a const subobject anywhere in the value.
        std::optional<bool> canAssignOwnedUnion(SemaSession& Session, TypeId Root, core::SourceId Source, core::SourceRange Span)
        {
            const auto& Types = Session.typeTable();
            std::vector<TypeId> Work{Root};
            std::unordered_set<TypeId> Seen;
            while (!Work.empty())
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), std::nullopt);
                const auto Type = Work.back();
                Work.pop_back();
                if (!Seen.insert(Type).second)
                {
                    continue;
                }
                const auto& T = Types.get(Type);
                if (T.Kind == SemTypeKind::Nominal || T.Kind == SemTypeKind::NominalInstance)
                {
                    const auto* Info = Session.layoutTable().findNominalInfo(Type);
                    if (Type != Root)
                    {
                        Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Type), Source, Span, Info != nullptr);
                    }
                    INK_RETURN_IF(!Info, std::nullopt);
                    for (const auto& Field : Info->Fields)
                    {
                        INK_RETURN_IF(Field.IsRef || Field.IsConst, false);
                        Work.push_back(Field.FieldType);
                    }
                }
                else if (T.Kind == SemTypeKind::Array)
                {
                    Work.push_back(T.ElementType);
                }
                else if (T.Kind == SemTypeKind::Tuple)
                {
                    Work.insert(Work.end(), T.TupleElements.begin(), T.TupleElements.end());
                }
                INK_RETURN_IF(T.Kind == SemTypeKind::Reference || hir::hasTypeFlag(T.Flags, TypeFlags::IsNonMovable), false);
            }
            return true;
        }

        std::string_view comparisonName(ProtocolOpKind Op)
        {
            switch (Op)
            {
            case HasEq:
                return protocolName(ProtocolMethod::Equal);
            case HasLt:
                return protocolName(ProtocolMethod::Less);
            case HasLe:
                return protocolName(ProtocolMethod::LessEqual);
            case HasGt:
                return protocolName(ProtocolMethod::Greater);
            case HasGe:
                return protocolName(ProtocolMethod::GreaterEqual);
            default:
                INK_PANIC("expected a comparison operation");
            }
        }
    } // namespace

    std::optional<bool> TypeChecker::queryProtocol(ProtocolOpKind Op, TypeId Type, ModuleId From, ModuleId TemplateDefinition, core::SourceId Source, core::SourceRange Span)
    {
        INK_RETURN_IF(!Session.typeTable().contains(Type) || Type == Session.typeTable().builtinError(), std::nullopt);
        const auto Key = QueryKey::makeProtocol(Op, Type, From, TemplateDefinition);
        const auto Read = [&]()
        {
            return Session.findProtocolCapability(Key);
        };
        const auto Check = [&]()
        {
            const auto Answer = checkProtocol(Key, Source, Span);
            INK_RETURN_IF(!Answer, QueryOutcome::Failure);
            Session.storeProtocolCapability(Key, *Answer);
            return QueryOutcome::Success;
        };
        const auto Failure = []() -> std::optional<bool>
        {
            return std::nullopt;
        };
        return runQuery(Session.queryEngine(), Key, Source, Span, Read, Check, Failure);
    }

    bool TypeChecker::isCopyConstructible(TypeId Type, core::SourceRange Span)
    {
        return queryProtocol(CopyConstructible, Type, Active->OwnerModule, {}, Active->Source, Span).value_or(false);
    }

    std::optional<bool> TypeChecker::checkProtocol(const QueryKey& Key, core::SourceId Source, core::SourceRange Span)
    {
        const auto Op = static_cast<ProtocolOpKind>(Key.SubOpCode);
        const auto& Table = Session.typeTable();
        const auto& T = Table.get(Key.TargetType);
        const bool Construct = Op == CopyConstructible;
        const bool Move = Op == MoveAssignable;
        const bool Comparison = !Construct && !Move && Op != CopyAssignable;
        const auto Child = [&](TypeId Type, ModuleId From) -> std::optional<bool>
        {
            const auto& Part = Table.get(Type);
            if (Part.Kind == SemTypeKind::Reference)
            {
                INK_RETURN_IF(!Comparison, Construct);
                Type = Part.ElementType;
            }
            return queryProtocol(Op, Type, From, Key.TemplateDefModule, Source, Span);
        };

        const auto RecordFlagInputs = [&]()
        {
            for (const auto Input : Session.nominalFlagInputs(Key.TargetType))
            {
                Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Input), Source, Span);
            }
        };
        INK_RETURN_IF(T.Kind == SemTypeKind::Void || T.Kind == SemTypeKind::Reference || T.Kind == SemTypeKind::UntypedNullptr || hir::hasTypeFlag(T.Flags, TypeFlags::IsOpaqueFfi) || hir::hasTypeFlag(T.Flags, TypeFlags::IsInterface), false);
        switch (T.Kind)
        {
        case SemTypeKind::Array:
        case SemTypeKind::Slice:
            INK_RETURN_IF(!Comparison && T.Kind == SemTypeKind::Slice, true);
            INK_RETURN_IF(Comparison && Op != HasEq, false);
            return Child(T.ElementType, Key.QueryingModule);
        case SemTypeKind::Tuple:
            INK_RETURN_IF(Comparison && Op != HasEq, false);
            for (const auto Part : T.TupleElements)
            {
                const auto Available = Child(Part, Key.QueryingModule);
                INK_RETURN_IF(!Available || !*Available, Available);
            }
            return true;
        case SemTypeKind::Closure:
            RecordFlagInputs();
            INK_RETURN_IF(Comparison || hir::hasTypeFlag(T.Flags, TypeFlags::IsNonMovable), false);
            INK_RETURN_IF(Move, true);
            for (const auto& Capture : T.ClosureCaptures)
            {
                if (!Capture.IsRef)
                {
                    const auto Available = queryProtocol(CopyConstructible, Capture.FieldType, Key.QueryingModule, Key.TemplateDefModule, Source, Span);
                    INK_RETURN_IF(!Available || !*Available, Available);
                }
            }
            return true;
        case SemTypeKind::Function:
            return Move || ((!Comparison || Op == HasEq) && T.FuncSig && hir::isSingleSlotFunction(*T.FuncSig));
        case SemTypeKind::Pointer:
            return !Comparison || Op == HasEq || !hir::hasTypeFlag(Table.get(T.ElementType).Flags, TypeFlags::IsInterface);
        case SemTypeKind::Bool:
        case SemTypeKind::MetaType:
            return !Comparison || Op == HasEq;
        case SemTypeKind::CodeFragment:
            return !Comparison;
        case SemTypeKind::Nominal:
        case SemTypeKind::NominalInstance:
            break;
        default:
            return hir::isNumericScalarType(T) || T.Kind == SemTypeKind::Char || T.Kind == SemTypeKind::String || T.Kind == SemTypeKind::ComptimeInt || T.Kind == SemTypeKind::ComptimeFloat;
        }

        INK_RETURN_IF(Table.isTaskInstance(Key.TargetType) || Table.isGeneratorInstance(Key.TargetType, hir::GeneratorKind::Sync) || Table.isGeneratorInstance(Key.TargetType, hir::GeneratorKind::Async), Move);
        const auto* Info = Session.layoutTable().findNominalInfo(Key.TargetType);
        const auto* Header = Session.findLoadedDeclHeader(T.NominalDef);
        Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Key.TargetType), Source, Span, Info != nullptr);
        INK_RETURN_IF(!Info || !Header, std::nullopt);
        if (!Comparison && !Construct && hir::hasTypeFlag(T.Flags, TypeFlags::IsNonMovable))
        {
            RecordFlagInputs();
            return false;
        }
        INK_RETURN_IF(Header->Kind == SemDeclKind::Enum && (!Comparison || Op == HasEq), true);
        INK_RETURN_IF(Comparison, checkComparisonProtocol(Key, Source, Span));
        if (Header->Kind == SemDeclKind::Union)
        {
            INK_RETURN_IF(Move, canAssignOwnedUnion(Session, Key.TargetType, Source, Span));
            RecordFlagInputs();
            return hir::hasTypeFlag(T.Flags, TypeFlags::IsPlainUnion);
        }
        const auto* Attrs = Session.readDecodedHeaderAttrs(T.NominalDef, Source, Span);
        INK_RETURN_IF(!Attrs && Header->requiresAttributeDecode(), std::nullopt);
        INK_RETURN_IF(!Move && Attrs && Attrs->IsNonCopyable, false);
        const auto& Explicit = Construct ? Info->CopyCtor : Move ? Info->MoveAssign
                                                                 : Info->CopyAssign;
        const bool Declared = Construct ? Info->HasUserCopyCtor : Move ? Info->HasUserMoveAssign
                                                                       : Info->HasUserCopyAssign;
        if (Declared)
        {
            Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::DeclSignature, Explicit.MethodDef, Explicit.InstanceKey), Source, Span);
            return VisibilityChecker(Session).canAccess(Explicit.MethodDef, VisibilityAccessContext{.FromModule = Key.QueryingModule});
        }

        // User participation disables all implicit methods. Missing move
        // assignment may still fall back to copy assignment, whereas a present
        // inaccessible move method has already stopped above.
        const auto Fallback = [&]() -> std::optional<bool>
        {
            INK_RETURN_IF(!Move, false);
            return queryProtocol(CopyAssignable, Key.TargetType, Key.QueryingModule, Key.TemplateDefModule, Source, Span);
        };
        INK_RETURN_IF(Info->HasUserDeinit || Info->HasUserCopyCtor || Info->HasUserCopyAssign || Info->HasUserMoveAssign, Fallback());
        if (Construct && hir::hasTypeFlag(T.Flags, TypeFlags::IsNonMovable))
        {
            RecordFlagInputs();
            return false;
        }
        const ModuleId Owner{T.NominalDef.ModuleIndex};
        if (Info->DirectBaseType.valid())
        {
            const auto Base = Child(Info->DirectBaseType, Owner);
            INK_RETURN_IF(!Base, std::nullopt);
            INK_RETURN_IF(!*Base, Fallback());
        }
        for (const auto& Field : Info->Fields.subspan(Info->DirectFieldStartIndex))
        {
            INK_RETURN_IF(!Construct && (Field.IsConst || Field.IsRef), Fallback());
            if (!Field.IsRef)
            {
                const auto Part = Child(Field.FieldType, Owner);
                INK_RETURN_IF(!Part, std::nullopt);
                INK_RETURN_IF(!*Part, Fallback());
            }
        }
        return true;
    }

    std::optional<bool> TypeChecker::checkComparisonProtocol(const QueryKey& Key, core::SourceId Source, core::SourceRange Span)
    {
        const auto Op = static_cast<ProtocolOpKind>(Key.SubOpCode);
        const auto& Table = Session.typeTable();
        const auto& T = Table.get(Key.TargetType);
        const auto* Members = Session.findExpandedContainer(T.NominalDef, T.InstanceKey);
        Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, T.NominalDef, T.InstanceKey), Source, Span, Members != nullptr);
        INK_RETURN_IF(!Members, std::nullopt);
        const auto Name = comparisonName(Op);
        const auto& Symbols = Session.nameResolver().scope(Members->ContainerScope).Symbols;
        const auto It = Symbols.find(core::NamePool::instance().intern(Name));
        INK_RETURN_IF(It == Symbols.end(), false);
        const VisibilityAccessContext Access{.FromModule = Key.QueryingModule};
        VisibilityChecker Visibility(Session);
        std::vector<hir::DefId> Candidates;
        for (const auto& Entry : It->second)
        {
            const auto* Member = Session.findLoadedDeclHeader(Entry.Def);
            if (!Member || Member->Kind != SemDeclKind::Method || Member->IsStatic || Member->IsTemplate || !Visibility.canAccess(Entry.Def, Access))
            {
                continue;
            }
            INK_RETURN_IF(!Types.resolveFuncSignature(Entry.Def), std::nullopt);
            const auto* Detail = Session.readFunctionSignature(Entry.Def, Source, Span);
            INK_RETURN_IF(!Detail, std::nullopt);
            if (Detail->Signature.ReceiverIsConstRef && Detail->Signature.CanonicalSig.ReturnType == Table.builtinBool())
            {
                Candidates.push_back(Entry.Def);
            }
        }
        INK_RETURN_IF(Candidates.empty(), false);
        // Probe the same conversions as an ordinary call, without manufacturing
        // a HIR expression, an operand slot or any executable method body.
        std::array<frontend::ast::Argument, 1U> Args{};
        Args.front().Span = Span;
        std::array<CheckedExprResult, 1U> Values{};
        Values.front().Type = Key.TargetType;
        Values.front().Category = hir::PlaceCategory::ConstPlace;
        Values.front().Payload = static_cast<const hir::HirExpr*>(nullptr);
        const auto Plan = Overloads.resolveDirectCall(Name, Candidates, Args, Values, hir::hasTypeFlag(T.Flags, TypeFlags::IsComptimeOnly), Source, Span, false);
        INK_RETURN_IF(!Plan, false);
        const auto Param = Plan->Arguments.front().ParameterType;
        INK_RETURN_IF(Table.get(Param).Kind == SemTypeKind::Reference, true);
        return queryProtocol(CopyConstructible, Param, Key.QueryingModule, Key.TemplateDefModule, Source, Span);
    }
} // namespace ink::sema
