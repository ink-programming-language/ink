#ifndef INK_HIR_HIR_STMT_H
#define INK_HIR_HIR_STMT_H

#include "ink/frontend/ast/ast_common.h"
#include "ink/hir/hir_module.h"

#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>

namespace ink::hir
{
    class HirArena;
    class HirExpr;

    enum class HirStmtKind : std::uint8_t
    {
#define INK_HIR_STMT(Kind, Type, ...) Kind,
#include "ink/hir/hir_stmt.def"
#undef INK_HIR_STMT
    };

    std::optional<frontend::ast::BinaryOpKind> compoundAssignToBinaryOp(frontend::ast::AssignOpKind Op) noexcept;

    enum class AssignmentMode : std::uint8_t
    {
        Undetermined,
        FirstOrRebuildInit,
        Update,
        ConditionalInitOrUpdate,
        Unreachable,
    };

    enum class AssignmentInitKind : std::uint8_t
    {
        None,
        Direct,
        Copy,
        ClassValueSliceCopy,
    };

    enum class AssignmentUpdateKind : std::uint8_t
    {
        None,
        CopyAssign,
        MoveAssign,
        Elementwise,
        BuiltinCopy,
        BuiltinMove,
        TrivialBitwiseStore,
        UnalignedPackedScalarOp,
    };

    struct AssignmentUpdate
    {
            AssignmentUpdateKind Kind = AssignmentUpdateKind::None;
            ResolvedMethodRef Method;
            std::span<const AssignmentUpdate> Elements;
    };

    struct AssignmentPlan
    {
            AssignmentInitKind Init = AssignmentInitKind::None;
            ResolvedMethodRef CopyCtorMethod;
            AssignmentUpdate Update;
            LocalSlotId OwnedSourceSlot;
            DropFlagId TargetDropFlag;
    };

    enum class SwitchPatternKind : std::uint8_t
    {
        SingleValue,
        ClosedRange,
    };

    enum class ReturnTransferKind : std::uint8_t
    {
        DirectOrCopy,
        ImplicitMove,
    };

    struct HirSwitchPattern
    {
            SwitchPatternKind Kind = SwitchPatternKind::SingleValue;
            ConstValId LowOrSingle;
            ConstValId HighBound;
    };

    struct HirSwitchArm
    {
            std::span<const HirSwitchPattern> Patterns;
            const HirBlockStmt* Body = nullptr;
    };

    class HirStmt
    {
        public:
            constexpr HirStmtKind kind() const noexcept
            {
                return Kind;
            }

            constexpr HirOriginId origin() const noexcept
            {
                return Origin;
            }

            constexpr core::SourceId source() const noexcept
            {
                return Source;
            }

            constexpr core::SourceRange span() const noexcept
            {
                return Span;
            }

        protected:
            friend class HirArena;

            constexpr HirStmt(HirStmtKind Kind, core::SourceId Source, core::SourceRange Span, HirOriginId Origin) noexcept
                : Kind(Kind),
                  Source(Source),
                  Span(Span),
                  Origin(Origin)
            {
            }

        private:
            HirStmtKind Kind;
            core::SourceId Source;
            core::SourceRange Span;
            HirOriginId Origin;
    };

    class HirBlockStmt final : public HirStmt
    {
        public:
            CleanupScopeId Scope;
            std::uint32_t BreakTargetId = 0;
            std::span<const HirStmt* const> Statements;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirSlotInitStmt final : public HirStmt
    {
        public:
            LocalSlotId Slot;
            const HirExpr* InitValue = nullptr;
            std::span<const StmtTemporaryCleanup> StmtTemporaries;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirAssignStmt final : public HirStmt
    {
        public:
            AssignmentMode Mode = AssignmentMode::Undetermined;
            const HirExpr* Target = nullptr;
            const HirExpr* Value = nullptr;
            TypeId OriginalSourceType;
            bool BorrowsOwnedSubobject = false;
            AssignmentPlan Plan;
            frontend::ast::AssignOpKind Op = frontend::ast::AssignOpKind::Assign;

            bool isCompoundAssign() const noexcept
            {
                return Op != frontend::ast::AssignOpKind::Assign;
            }

            PlaceCategory OriginalSourceCategory = PlaceCategory::Rvalue;
            std::span<const StmtTemporaryCleanup> StmtTemporaries;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirExprStmt final : public HirStmt
    {
        public:
            const HirExpr* Expr = nullptr;
            std::span<const StmtTemporaryCleanup> StmtTemporaries;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirSetDropFlagStmt final : public HirStmt
    {
        public:
            DropFlagId Flag;
            bool Value = false;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirIfStmt final : public HirStmt
    {
        public:
            const HirExpr* Cond = nullptr;
            std::span<const StmtTemporaryCleanup> CondTemporaries;
            const HirBlockStmt* ThenBlock = nullptr;
            const HirBlockStmt* ElseBlock = nullptr;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirWhileStmt final : public HirStmt
    {
        public:
            CleanupScopeId OuterScope;
            const HirExpr* Cond = nullptr;
            std::span<const StmtTemporaryCleanup> CondTemporaries;
            bool CondIsLiteralTrue = false;
            const HirBlockStmt* BodyBlock = nullptr;
            std::uint32_t LoopTargetId = 0;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirDoWhileStmt final : public HirStmt
    {
        public:
            CleanupScopeId OuterScope;
            const HirBlockStmt* BodyBlock = nullptr;
            const HirExpr* Cond = nullptr;
            std::span<const StmtTemporaryCleanup> CondTemporaries;
            bool CondIsLiteralTrue = false;
            std::uint32_t LoopTargetId = 0;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirForClassicStmt final : public HirStmt
    {
        public:
            CleanupScopeId InitScope;
            std::span<const HirStmt* const> InitStmts;
            const HirExpr* Cond = nullptr;
            std::span<const StmtTemporaryCleanup> CondTemporaries;
            bool CondIsLiteralTrue = false;
            const HirBlockStmt* BodyBlock = nullptr;
            const HirBlockStmt* StepBlock = nullptr;
            std::uint32_t LoopTargetId = 0;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirSwitchStmt final : public HirStmt
    {
        public:
            CleanupScopeId InitScope;
            std::span<const HirStmt* const> InitStmts;
            CleanupScopeId ScrutineeScope;
            const HirExpr* Scrutinee = nullptr;
            bool IsStringSwitch = false;
            bool CasesCoverFullDomain = false;
            std::span<const HirSwitchArm> Arms;
            const HirBlockStmt* DefaultBlock = nullptr;
            std::uint32_t SwitchTargetId = 0;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirYieldStmt final : public HirStmt
    {
        public:
            const HirExpr* Value = nullptr;
            std::uint32_t SuspendId = 0;
            std::span<const StmtTemporaryCleanup> StmtTemporaries;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirReturnStmt final : public HirStmt
    {
        public:
            CleanupScopeId FromScope;
            const HirExpr* Value = nullptr;
            ReturnTransferKind TransferKind = ReturnTransferKind::DirectOrCopy;
            ResolvedMethodRef CopyCtorMethod;
            std::span<const StmtTemporaryCleanup> StmtTemporaries;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirJumpStmt final : public HirStmt
    {
        public:
            CleanupScopeId FromScope;
            CleanupScopeId TargetScope;
            std::uint32_t TargetLoopOrSwitchId = 0;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirDeferRegStmt final : public HirStmt
    {
        public:
            CleanupScopeId Scope;
            std::uint32_t ActionIndex = 0;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirRollbackClassVptrStmt final : public HirStmt
    {
        public:
            LocalSlotId SelfSlot;
            TypeId TargetBaseClass;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirUnreachableStmt final : public HirStmt
    {
        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    static_assert(std::is_trivially_destructible_v<HirBlockStmt>);
    static_assert(std::is_trivially_destructible_v<HirSlotInitStmt>);
    static_assert(std::is_trivially_destructible_v<HirAssignStmt>);
    static_assert(std::is_trivially_destructible_v<HirExprStmt>);
    static_assert(std::is_trivially_destructible_v<HirSetDropFlagStmt>);
    static_assert(std::is_trivially_destructible_v<HirIfStmt>);
    static_assert(std::is_trivially_destructible_v<HirWhileStmt>);
    static_assert(std::is_trivially_destructible_v<HirDoWhileStmt>);
    static_assert(std::is_trivially_destructible_v<HirForClassicStmt>);
    static_assert(std::is_trivially_destructible_v<HirSwitchStmt>);
    static_assert(std::is_trivially_destructible_v<HirYieldStmt>);
    static_assert(std::is_trivially_destructible_v<HirReturnStmt>);
    static_assert(std::is_trivially_destructible_v<HirJumpStmt>);
    static_assert(std::is_trivially_destructible_v<HirDeferRegStmt>);
    static_assert(std::is_trivially_destructible_v<HirRollbackClassVptrStmt>);
    static_assert(std::is_trivially_destructible_v<HirUnreachableStmt>);
} // namespace ink::hir

#endif
