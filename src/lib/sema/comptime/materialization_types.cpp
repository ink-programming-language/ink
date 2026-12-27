#include "ink/sema/comptime/value_materializer.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/qualification.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <deque>
#include <string>
#include <unordered_map>

namespace ink::sema
{
    namespace
    {
        using hir::SemTypeKind;
        using hir::TypeFlags;
        using hir::TypeId;

        // Each view switches the element to readonly sharing, even when the
        // containing object is owned. Visiting a TypeId alone loses this edge.
        struct TypeNode
        {
                QueryKey Key;
                MaterializeTypeResult Result{};
                std::vector<QueryKey> Children;
                std::vector<QueryKey> Inputs;

                bool expand(SemaSession& Session)
                {
                    const auto Type = Key.TargetType;
                    const auto& T = Session.typeTable().get(Type);
                    const bool Shared = Key.Kind == QueryKind::MaterializeSharedType;
                    const auto Reject = [&](MaterializeFailure Why)
                    {
                        Result = {Why, Type};
                        return true;
                    };
                    // Propagate inherited failures through actual qualification edges.
                    // A raw pointer or callback only reads flags of the types it names.
                    const bool SharedView = T.Kind == SemTypeKind::Slice && T.IsConstQual;
                    const bool Container = T.Kind == SemTypeKind::Array || T.Kind == SemTypeKind::Tuple || SharedView;
                    const bool CompileTimeOnly = !Container && hir::hasTypeFlag(T.Flags, TypeFlags::IsComptimeOnly);
                    if (CompileTimeOnly || T.Kind == SemTypeKind::Pointer || T.Kind == SemTypeKind::Function || (T.Kind == SemTypeKind::Slice && !SharedView))
                    {
                        for (const auto Id : Session.nominalFlagInputs(Type))
                        {
                            Inputs.push_back(QueryKey::makeType(QueryKind::NominalInfoBuild, Id));
                        }
                    }
                    INK_RETURN_IF(CompileTimeOnly, Reject(MaterializeFailure::CompileTimeOnly));
                    switch (T.Kind)
                    {
                    case SemTypeKind::Bool:
                    case SemTypeKind::Char:
                    case SemTypeKind::Int:
                    case SemTypeKind::UInt:
                    case SemTypeKind::ISize:
                    case SemTypeKind::USize:
                    case SemTypeKind::Float32:
                    case SemTypeKind::Float64:
                    case SemTypeKind::String:
                    case SemTypeKind::Pointer:
                        return true;
                    case SemTypeKind::Function:
                        return (T.FuncSig && hir::isSingleSlotFunction(*T.FuncSig)) || Reject(MaterializeFailure::UnsupportedRepresentation);
                    case SemTypeKind::Slice:
                        if (SharedView)
                        {
                            Children.push_back(QueryKey::makeType(QueryKind::MaterializeSharedType, T.ElementType));
                        }
                        return true;
                    case SemTypeKind::Array:
                        Children.push_back(QueryKey::makeType(Key.Kind, T.ElementType));
                        return true;
                    case SemTypeKind::Tuple:
                        for (const auto Element : T.TupleElements)
                        {
                            Children.push_back(QueryKey::makeType(Key.Kind, Element));
                        }
                        return true;
                    case SemTypeKind::Nominal:
                    case SemTypeKind::NominalInstance:
                        {
                            Inputs.push_back(QueryKey::makeType(QueryKind::NominalInfoBuild, Type));
                            INK_RETURN_IF(hir::hasTypeFlag(T.Flags, TypeFlags::IsClass) || hir::hasTypeFlag(T.Flags, TypeFlags::IsInterface) || hir::hasTypeFlag(T.Flags, TypeFlags::IsOpaqueFfi), Reject(MaterializeFailure::UnsupportedRepresentation));
                            const auto* Info = Session.layoutTable().findNominalInfo(Type);
                            INK_RETURN_IF(!Info, false);
                            INK_RETURN_IF(Info->HasUserDeinit || Info->HasUserCopyCtor || Info->HasUserCopyAssign || Info->HasUserMoveAssign, Reject(MaterializeFailure::UserLifecycle));
                            for (const auto& Field : Info->Fields)
                            {
                                INK_RETURN_IF(Field.IsRef, Reject(MaterializeFailure::UnsupportedRepresentation));
                                INK_RETURN_IF(Shared && Field.IsMutableAttr, Reject(MaterializeFailure::InteriorMutability));
                                Children.push_back(QueryKey::makeType(Key.Kind, Field.FieldType));
                            }
                            return true;
                        }
                    default:
                        return Reject(MaterializeFailure::UnsupportedRepresentation);
                    }
                }
        };

        std::optional<MaterializeTypeResult> queryType(SemaSession& Session, TypeId Type, MaterializeTargetKind Target, core::SourceId Source, core::SourceRange Span)
        {
            INK_RETURN_IF(!Session.typeTable().contains(Type) || Type == Session.typeTable().builtinError(), std::nullopt);
            auto& Queries = Session.queryEngine();
            const auto Key = QueryKey::makeType(Target == MaterializeTargetKind::ReadonlyShared ? QueryKind::MaterializeSharedType : QueryKind::MaterializeOwnedType, Type);
            QueryGuard Root(Queries, Key, Source, Span);
            INK_RETURN_IF(Root.enterResult() == QueryEnterResult::CacheHitCompleted, Session.findMaterializeTypeResult(Key));
            INK_RETURN_IF(Root.enterResult() != QueryEnterResult::Entered, std::nullopt);

            std::deque<TypeNode> Nodes;
            std::unordered_map<QueryKey, std::size_t, QueryKeyHash> Indices;
            std::vector<std::vector<std::size_t>> Predecessors;
            std::vector<std::optional<std::size_t>> Failures;
            const auto Add = [&](const QueryKey& Child)
            {
                const auto [It, Added] = Indices.emplace(Child, Nodes.size());
                if (Added)
                {
                    Nodes.emplace_back().Key = Child;
                    Predecessors.emplace_back();
                    Failures.emplace_back();
                }
                return It->second;
            };
            Add(Key);
            for (std::size_t I = 0U; I < Nodes.size(); ++I)
            {
                auto& Node = Nodes[I];
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), std::nullopt);
                if (const auto Cached = Session.findMaterializeTypeResult(Node.Key))
                {
                    Node.Result = *Cached;
                }
                else if (!Node.expand(Session))
                {
                    for (const auto& Input : Node.Inputs)
                    {
                        Queries.recordDependency(Input, Source, Span, false);
                    }
                    return std::nullopt;
                }
                if (Node.Result.Failure != MaterializeFailure::None)
                {
                    Failures[I] = I;
                }
                for (const auto& Child : Node.Children)
                {
                    const auto ChildIndex = Add(Child);
                    Predecessors[ChildIndex].push_back(I);
                }
            }
            solveQualification(Predecessors, Failures);

            // Publish only final answers. Back edges are dependencies, not
            // recursive evaluations. Versioned writes follow candidate scope.
            for (std::size_t I = Nodes.size(); I-- > 0U;)
            {
                const auto& Node = Nodes[I];
                std::optional<QueryGuard> Guard;
                if (I != 0U)
                {
                    Guard.emplace(Queries, Node.Key, Source, Span);
                    if (Guard->enterResult() == QueryEnterResult::CacheHitCompleted)
                    {
                        continue;
                    }
                    INK_RETURN_IF(Guard->enterResult() != QueryEnterResult::Entered, std::nullopt);
                }
                for (const auto& Input : Node.Inputs)
                {
                    Queries.recordDependency(Input, Source, Span);
                }
                for (const auto& Child : Node.Children)
                {
                    Queries.recordDependency(Child, Source, Span);
                }
                const auto Result = Failures[I] ? Nodes[*Failures[I]].Result : Node.Result;
                Session.storeMaterializeTypeResult(Node.Key, Result);
                INK_RETURN_IF((Guard ? *Guard : Root).finish(QueryOutcome::Success) != QueryStatus::Completed, std::nullopt);
            }
            return Session.findMaterializeTypeResult(Key);
        }

        std::string_view describeFailure(MaterializeFailure Failure)
        {
            switch (Failure)
            {
            case MaterializeFailure::CompileTimeOnly:
                return "compile-time-only type";
            case MaterializeFailure::UnsupportedRepresentation:
                return "unsupported runtime representation";
            case MaterializeFailure::InteriorMutability:
                return "readonly shared storage cannot contain interior mutability";
            case MaterializeFailure::UserLifecycle:
                return "user-defined copy, assignment or destruction";
            case MaterializeFailure::None:
                return {};
            }
            INK_PANIC("invalid materialization failure");
        }
    } // namespace

    bool ValueMaterializer::isTypeAdmissible(TypeId Type, MaterializeTargetKind Target, core::SourceId Source, core::SourceRange Span) const
    {
        const auto Result = queryType(Session, Type, Target, Source, Span);
        return Result && Result->Failure == MaterializeFailure::None;
    }

    bool ValueMaterializer::checkTypeAdmissible(TypeId Type, MaterializeTargetKind Target, core::SourceId Source, core::SourceRange Span) const
    {
        const auto Result = queryType(Session, Type, Target, Source, Span);
        INK_RETURN_IF(!Result, false);
        INK_RETURN_IF(Result->Failure == MaterializeFailure::None, true);
        const auto Reason = formatTypeName(Session, Result->OffendingType) + " has " + std::string(describeFailure(Result->Failure));
        Session.diagEmitter().reportError<core::DiagnosticKind::SemaMaterializeTypeInadmissible>(Source, Span, formatTypeName(Session, Type), Reason);
        return false;
    }
} // namespace ink::sema
